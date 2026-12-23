//! One client connection, from the WebSocket handshake to the goodbye.

use std::collections::HashSet;
use std::net::IpAddr;
use std::sync::Arc;
use std::sync::atomic::Ordering::Relaxed;
use std::time::Duration;

use axum::extract::ws::{Message, WebSocket};
use futures_util::stream::{SplitSink, SplitStream};
use futures_util::{SinkExt, StreamExt};
use openspeak_protocol::{
    BOUND_CLIENT, ClientMessage, DecodeError, ENCRYPTED_CLIENT, ErrorCode, OLDEST_CLIENT,
    ServerMessage, SessionId, decode, encode,
};
use tokio::sync::mpsc;
use tokio::time::{Instant, timeout};
use tracing::{info, warn};

use crate::access::Rate;
use crate::hub::{self, OUTBOX_CAPACITY, allow};
use crate::refusal::{Refusal, refuse};
use crate::server::{Credentials, Server, random_hex};

const HELLO_TIMEOUT: Duration = Duration::from_secs(10);
const PING_INTERVAL: Duration = Duration::from_secs(15);
/// No traffic at all, not even pongs, for this long means the client is gone.
const IDLE_TIMEOUT: Duration = Duration::from_secs(40);
const SEND_TIMEOUT: Duration = Duration::from_secs(10);
/// Of all messages of a client, whatever they are, against flooding. Far more than people
/// cause, also with many file transfers starting at once; beyond, the connection ends.
const MESSAGE_RATE: Rate = Rate { count: 200, seconds: 10 };
/// Of the packets of sound a bot sends. The shortest ones last 2.5 ms, which makes 400 a second.
const SOUND_RATE: Rate = Rate { count: 5000, seconds: 10 };
/// Pictures a client may ask for in one message. No more of their names fit into one anyway.
const MAX_ICONS: usize = 1000;
/// The largest packet Opus can produce for one frame.
const MAX_SOUND: usize = 1275;
const TOO_MANY_MESSAGES: Refusal =
    refuse(ErrorCode::Flooding, "too many messages in a short time, disconnected");

/// `encrypted`: the connection, as far as this server can tell.
pub async fn run(socket: WebSocket, server: Arc<Server>, ip: IpAddr, encrypted: bool) {
    let (sink, mut stream) = socket.split();
    let (outbox, outgoing) = mpsc::channel(OUTBOX_CAPACITY);
    let mut writer = tokio::spawn(write(sink, outgoing));

    match timeout(HELLO_TIMEOUT, login(&mut stream, &server, ip, encrypted, &outbox)).await {
        Ok(Some((id, bot))) => {
            let account = server.hub.person(id).ok().and_then(|person| person.account_id);
            info!(session = id, account, %ip, "connected");
            // From here on only the hub keeps the connection open: when it drops
            // the session, the writer finishes and the connection ends.
            let replies = outbox.downgrade();
            drop(outbox);
            tokio::select! {
                () = read(&mut stream, &server, id, bot, &replies) => {}
                _ = &mut writer => {}
            }
            server.hub.remove(id);
            info!(session = id, "disconnected");
        }
        // Let the writer deliver the reason for the refusal.
        Ok(None) | Err(_) => drop(outbox),
    }
    if !writer.is_finished() && timeout(SEND_TIMEOUT, &mut writer).await.is_err() {
        writer.abort();
    }
}

async fn login(
    stream: &mut SplitStream<WebSocket>,
    server: &Server,
    ip: IpAddr,
    encrypted: bool,
    outbox: &mpsc::Sender<ServerMessage>,
) -> Option<(SessionId, bool)> {
    // Profiles sign it, which proves they hold their key, now and here.
    let Ok(nonce) = random_hex() else { return None };
    let server_id = server.server_id().to_owned();
    let bound = server.knows_its_certificate(encrypted);
    let challenge =
        ServerMessage::Challenge { nonce: nonce.clone(), server_id: server_id.clone(), bound };
    if outbox.try_send(challenge).is_err() {
        return None;
    }
    let first = loop {
        match next_frame(stream).await? {
            Frame::Ping => {}
            frame => break frame,
        }
    };
    let Frame::Text(hello) = first else {
        let refusal = error(ErrorCode::NotAuthenticated, "the first message must be hello");
        let _ = outbox.try_send(refusal);
        return None;
    };
    let error = match decode(&hello) {
        Ok(ClientMessage::Hello {
            nickname,
            password,
            identity,
            account_password,
            bot_key,
            h264,
        }) => {
            let key = match (&identity, &account_password, &bot_key) {
                (Some(identity), None, None) => match server
                    .verify_identity(identity, &nonce, &server_id)
                {
                    Ok(key)
                        if bound && identity.server.is_none() && server.needs_bound_login(&key) =>
                    {
                        let _ = outbox.try_send(ServerMessage::Error {
                            code: ErrorCode::UnsupportedVersion,
                            message: "this login does not say for which server it is".to_owned(),
                            client: Some(BOUND_CLIENT.to_owned()),
                        });
                        return None;
                    }
                    Ok(key) => Some(key),
                    Err(refusal) => {
                        let _ = outbox.try_send(refused(refusal));
                        return None;
                    }
                },
                _ => None,
            };
            let credentials = match (account_password.as_deref(), bot_key.as_deref(), &key) {
                (_, Some(key), _) => Some(Credentials::Bot(key)),
                (Some(password), None, _) => Some(Credentials::Account(password)),
                (None, None, Some(public_key)) => Some(Credentials::Profile {
                    public_key,
                    password: password.as_deref(),
                    bound: identity.as_ref().is_some_and(|i| i.server.is_some()),
                }),
                (None, None, None) => None,
            };
            match credentials {
                Some(credentials) => {
                    let bot = matches!(credentials, Credentials::Bot(_));
                    match server.login(&nickname, credentials, ip, outbox.clone()).await {
                        Ok(id) => {
                            server.hub.set_h264(id, h264 && !bot);
                            return Some((id, bot));
                        }
                        Err(refusal) => refused(refusal),
                    }
                }
                None => error(
                    ErrorCode::ProfileRequired,
                    "this server needs a profile, a newer OpenSpeak creates one",
                ),
            }
        }
        Ok(_) => error(ErrorCode::NotAuthenticated, "the first message must be hello"),
        Err(e) => decode_error(&e),
    };
    let _ = outbox.try_send(error);
    None
}

async fn read(
    stream: &mut SplitStream<WebSocket>,
    server: &Server,
    id: SessionId,
    bot: bool,
    replies: &mpsc::WeakSender<ServerMessage>,
) {
    let mut paid_until = std::time::Instant::now();
    let mut sound_until = paid_until;
    let mut sent_icons = HashSet::new();
    while let Some(frame) = next_frame(stream).await {
        // The sound of bots comes many times a second, and has a limit of its own.
        let sound = bot && matches!(frame, Frame::Binary(_));
        if !sound && !allow(&mut paid_until, MESSAGE_RATE) {
            warn!(session = id, "too many messages, disconnected");
            server.hub.eject(id, TOO_MANY_MESSAGES);
            return;
        }
        let text = match frame {
            Frame::Text(text) => text,
            Frame::Ping => continue,
            // Bots have no media connection and send their sound here, packet by packet.
            // The media part refuses what is faster than it plays, but only once it has seen it:
            // a flood must not get that far, as its queues have no end.
            Frame::Binary(packet) if bot => {
                let media = server.hub.media();
                if packet.len() <= MAX_SOUND && allow(&mut sound_until, SOUND_RATE) {
                    media.bot_sound(id, packet);
                } else {
                    media.stats().packets_rejected.fetch_add(1, Relaxed);
                }
                continue;
            }
            Frame::Binary(_) => {
                let refusal = error(ErrorCode::BadMessage, "only bots send sound this way");
                let Some(outbox) = replies.upgrade() else { return };
                if outbox.try_send(refusal).is_err() {
                    return;
                }
                continue;
            }
        };
        let result = match decode(&text) {
            // Offers are answered; everything else has visible effects or an error.
            Ok(ClientMessage::MediaOffer { sdp, screen_sound_slots }) => {
                let offer =
                    openspeak_media::Offer { sdp, screen_sound_slots: screen_sound_slots as usize };
                Err(match server.hub.media().connect(id, offer).await {
                    Ok(sdp) => ServerMessage::MediaAnswer { sdp },
                    Err(e) => {
                        warn!(session = id, "media setup failed: {e}");
                        error(ErrorCode::MediaFailed, &e.to_string())
                    }
                })
            }
            // Answered right here, so that the time measured is that of the line.
            Ok(ClientMessage::Ping { id: ping }) => Err(ServerMessage::Pong { id: ping }),
            Ok(ClientMessage::GetChannelIcons { mut icons }) => {
                let Some(outbox) = replies.upgrade() else { return };
                icons.truncate(MAX_ICONS);
                // All at once, as every look at who has which holds up everybody else.
                for icon in server.hub.with_access(|access| access.icons_in_use(&icons)) {
                    // Each only once, so that asking again and again costs nothing.
                    if sent_icons.contains(icon) {
                        continue;
                    }
                    let Some(png) = server.icon(icon).await else { continue };
                    let icon = icon.to_owned();
                    sent_icons.insert(icon.clone());
                    // Waits while the line is busy, as many together would fill the outbox.
                    if outbox.send(ServerMessage::ChannelIcon { icon, png }).await.is_err() {
                        return;
                    }
                }
                Ok(())
            }
            Ok(message) => handle(message, server, id).await.map_err(refused),
            Err(e) => Err(decode_error(&e)),
        };
        if let Err(reply) = result {
            let Some(outbox) = replies.upgrade() else { return };
            if outbox.try_send(reply).is_err() {
                return;
            }
        }
    }
}

async fn handle(message: ClientMessage, server: &Server, id: SessionId) -> Result<(), Refusal> {
    match message {
        ClientMessage::Hello { .. } | ClientMessage::MediaOffer { .. } => {
            Err(refuse(ErrorCode::BadMessage, "already logged in"))
        }
        // Answered by the caller.
        ClientMessage::Ping { .. } | ClientMessage::GetChannelIcons { .. } => Ok(()),
        ClientMessage::Join { channel_id, password } => {
            server.join(id, channel_id, password.as_deref()).await
        }
        ClientMessage::SetState { muted, deafened, away } => {
            server.hub.set_state(id, muted, deafened, away);
            Ok(())
        }
        ClientMessage::SetWhisper { id: whisper, session_ids, channel_ids } => {
            server.hub.set_whisper(id, whisper, session_ids, channel_ids)
        }
        ClientMessage::SetSharing { sharing } => server.hub.set_sharing(id, sharing),
        ClientMessage::SetCamera { camera } => server.hub.set_camera(id, camera),
        ClientMessage::Watch { session_id, session_ids, sound } => {
            let sharers = session_ids.unwrap_or_else(|| session_id.into_iter().collect());
            server.hub.watch(id, &sharers, sound)
        }
        ClientMessage::SendChannelMessage { channel_id, text } => {
            server.hub.write_to_channel(id, channel_id, &text)
        }
        ClientMessage::SendPrivateMessage { session_id, text } => {
            server.hub.write_to_user(id, session_id, &text)
        }
        ClientMessage::OfferFile { channel_id, session_id, name, size, token, folder } => {
            let file = hub::OfferedFile { name: &name, size, token, folder };
            server.hub.offer_file(id, channel_id, session_id, file)
        }
        ClientMessage::AcceptFile { offer_id } => server.hub.accept_file(id, offer_id),
        ClientMessage::CancelFile { offer_id } => server.hub.cancel_file(id, offer_id),
        ClientMessage::FileSignal { offer_id, session_id, signal } => {
            server.hub.file_signal(id, offer_id, session_id, signal)
        }
        ClientMessage::CreateChannel { name, temporary, parent_id, password } => {
            server.create_channel(id, &name, temporary, parent_id, password.as_deref()).await
        }
        ClientMessage::DeleteChannel { channel_id } => server.delete_channel(id, channel_id).await,
        ClientMessage::MoveUser { session_id, channel_id } => {
            server.move_as(server.actor_of(id)?, Some(id), session_id, channel_id).await
        }
        ClientMessage::Kick { session_id, reason } => server.kick(id, session_id, &reason).await,
        ClientMessage::MuteUser { session_id, muted } => {
            server.mute_as(server.actor_of(id)?, session_id, muted).await
        }
        ClientMessage::Ban { session_id, reason, minutes } => {
            server.ban(id, session_id, &reason, minutes).await
        }
    }
}

enum Frame {
    Text(String),
    Binary(Vec<u8>),
    /// Already answered, but it counts like a message.
    Ping,
}

/// `None` once the connection is closed, broken or idle for too long.
async fn next_frame(stream: &mut SplitStream<WebSocket>) -> Option<Frame> {
    loop {
        match timeout(IDLE_TIMEOUT, stream.next()).await.ok()??.ok()? {
            Message::Text(text) => return Some(Frame::Text(text.to_string())),
            Message::Binary(data) => return Some(Frame::Binary(data.to_vec())),
            Message::Close(_) => return None,
            Message::Ping(_) => return Some(Frame::Ping),
            Message::Pong(_) => {}
        }
    }
}

async fn write(
    mut sink: SplitSink<WebSocket, Message>,
    mut outgoing: mpsc::Receiver<ServerMessage>,
) {
    let mut ping = tokio::time::interval_at(Instant::now() + PING_INTERVAL, PING_INTERVAL);
    loop {
        let message = tokio::select! {
            message = outgoing.recv() => match message {
                Some(message) => Message::Text(encode(&message).into()),
                None => break,
            },
            _ = ping.tick() => Message::Ping(Default::default()),
        };
        if !matches!(timeout(SEND_TIMEOUT, sink.send(message)).await, Ok(Ok(()))) {
            return;
        }
    }
    let _ = timeout(SEND_TIMEOUT, sink.close()).await;
}

/// Clients from before 0.1.6 knock without encryption. They learn which version encrypts, and
/// offer it as an update.
pub async fn refuse_unencrypted(mut socket: WebSocket) {
    let refusal = ServerMessage::Error {
        code: ErrorCode::UnsupportedVersion,
        message: "this server only takes encrypted connections".to_owned(),
        client: Some(ENCRYPTED_CLIENT.to_owned()),
    };
    let _ = timeout(SEND_TIMEOUT, socket.send(Message::Text(encode(&refusal).into()))).await;
    let _ = timeout(SEND_TIMEOUT, socket.close()).await;
}

fn refused(refusal: Refusal) -> ServerMessage {
    ServerMessage::Error { code: refusal.code, message: refusal.message.into_owned(), client: None }
}

fn error(code: ErrorCode, message: &str) -> ServerMessage {
    // Tells a client that is too old which version would do.
    let client = matches!(code, ErrorCode::UnsupportedVersion | ErrorCode::ProfileRequired)
        .then(|| OLDEST_CLIENT.to_owned());
    ServerMessage::Error { code, message: message.to_owned(), client }
}

fn decode_error(e: &DecodeError) -> ServerMessage {
    let code = match e {
        DecodeError::Version(_) => ErrorCode::UnsupportedVersion,
        DecodeError::Malformed(_) => ErrorCode::BadMessage,
    };
    error(code, &e.to_string())
}
