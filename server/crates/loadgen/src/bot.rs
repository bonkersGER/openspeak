//! One made-up client: logs in like a real one, keeps a media connection, talks when told to and
//! checks everything it hears.

use std::collections::{HashMap, HashSet};
use std::net::{IpAddr, SocketAddr};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use anyhow::{Context, Result, anyhow, bail};
use futures_util::{SinkExt, StreamExt};
use openspeak_protocol::{
    ChannelId, ClientMessage, MAX_WATCHED, OPUS_PAYLOAD_TYPE, SCREEN_SOUND, ServerMessage,
    SessionId, decode, encode,
};
use str0m::change::SdpAnswer;
use str0m::media::{Direction, MediaKind, Mid};
use str0m::net::{Protocol, Receive};
use str0m::rtp::{RtpPacket, RtpWrite};
use str0m::{Candidate, Event, Input, Output, Rtc};
use tokio::net::UdpSocket;
use tokio::sync::{mpsc, oneshot};
use tokio::time::{MissedTickBehavior, sleep_until, timeout};
use tokio_tungstenite::tungstenite::Message;

use crate::net::{Target, Ws};
use crate::packet::Stamp;
use crate::rng::Rng;
use crate::tally::Tally;

/// After moving, packets are not checked for this long: the server and the others learn of the
/// move a little later.
pub const SETTLE: Duration = Duration::from_millis(300);
const FRAME: Duration = Duration::from_millis(20);
const CONNECT_TIMEOUT: Duration = Duration::from_secs(20);
/// As the real client waits before trying again.
const RETRY: [u64; 5] = [1, 2, 5, 10, 30];

/// What all clients share.
pub struct Shared {
    pub target: Target,
    pub password: Option<String>,
    /// Receive streams each client negotiates, as the real client does.
    pub slots: usize,
    /// Whether to hear the sound of screens on streams of its own, if the server offers them,
    /// as newer clients do; otherwise among the voices, as older ones.
    pub screen_sound_apart: bool,
    pub run: u32,
    pub seed: u64,
    pub start: Instant,
    pub tally: Mutex<Tally>,
    /// Where everybody is, by number.
    pub roster: Mutex<Vec<Member>>,
}

impl Shared {
    pub fn tally(&self) -> std::sync::MutexGuard<'_, Tally> {
        self.tally.lock().expect("not poisoned")
    }

    fn roster(&self) -> std::sync::MutexGuard<'_, Vec<Member>> {
        self.roster.lock().expect("not poisoned")
    }

    fn micros(&self, at: Instant) -> u64 {
        at.saturating_duration_since(self.start).as_micros() as u64
    }
}

#[derive(Debug, Clone, Copy, Default)]
pub struct Member {
    pub session: Option<SessionId>,
    /// Confirmed by the server.
    pub channel: Option<ChannelId>,
    /// When it last asked to move or moved.
    pub moved: Option<Instant>,
    /// Whether its media connection is up.
    pub media: bool,
    /// Shares its screen, of which only the sound is sent.
    pub sharing: bool,
    /// Watches, with sound, everybody sharing in its channel.
    pub watching: bool,
}

impl Member {
    fn settled(&self, now: Instant) -> bool {
        self.moved.is_none_or(|m| now.saturating_duration_since(m) >= SETTLE)
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Talk {
    Silent,
    /// Some seconds of talking, some of silence, at random.
    Human,
    /// Never stops, like an open microphone.
    Always,
}

pub enum Command {
    Join(ChannelId),
    /// A temporary channel, which the client then is in.
    Create {
        name: String,
        reply: oneshot::Sender<Result<ChannelId, String>>,
    },
    Talk(Talk),
    /// Shares the screen, sending its sound all the time, or stops.
    Share(bool),
    /// Watches everybody who shares in the channel, with sound, or stops.
    Watch(bool),
    /// Drops the connection and comes back after this long.
    Away(Duration),
    Quit,
}

pub fn nickname(index: usize) -> String {
    format!("lg-{:03}", index + 1)
}

/// The same name gives the same profile, so that runs do not add new ones to the server.
fn profile_key(nickname: &str) -> aws_lc_rs::signature::Ed25519KeyPair {
    use aws_lc_rs::digest::{SHA256, digest};
    let seed = digest(&SHA256, format!("openspeak load generator {nickname}").as_bytes());
    aws_lc_rs::signature::Ed25519KeyPair::from_seed_unchecked(seed.as_ref())
        .expect("32 bytes are a seed")
}

/// What a client keeps across connections.
struct Bot {
    index: usize,
    name: String,
    shared: Arc<Shared>,
    commands: mpsc::UnboundedReceiver<Command>,
    rng: Rng,
    talk: Talk,
    /// Where it should be; joined again after reconnecting if it still exists.
    wanted: Option<ChannelId>,
    /// Packets sent, over all connections.
    seq: u32,
    sharing: bool,
    watching: bool,
    /// Packets of the sound of the screen sent, over all connections.
    screen_seq: u32,
}

/// How a connection ended.
enum End {
    Quit,
    Lost(String),
    Away(Duration),
}

pub async fn run(index: usize, shared: Arc<Shared>, commands: mpsc::UnboundedReceiver<Command>) {
    let rng = Rng::new(shared.seed ^ (index as u64).wrapping_mul(0x9e37_79b9_7f4a_7c15));
    let mut bot = Bot {
        index,
        name: nickname(index),
        shared,
        commands,
        rng,
        talk: Talk::Silent,
        wanted: None,
        seq: 0,
        sharing: false,
        watching: false,
        screen_seq: 0,
    };
    let mut failures = 0;
    loop {
        let began = Instant::now();
        let mut connected = false;
        let end = match timeout(CONNECT_TIMEOUT, Connection::open(&mut bot)).await {
            Ok(Ok(mut connection)) => {
                failures = 0;
                connected = true;
                bot.shared.tally().connect.add(began.elapsed());
                let end = connection.serve(&mut bot).await;
                connection.close(&bot).await;
                end
            }
            Ok(Err(e)) => End::Lost(format!("{e:#}")),
            Err(_) => End::Lost("connecting took too long".into()),
        };
        bot.shared.roster()[index] = Member::default();
        let wait = match end {
            End::Quit => return,
            End::Away(wait) => wait,
            End::Lost(why) => {
                {
                    let mut tally = bot.shared.tally();
                    if connected {
                        tally.reconnects += 1;
                    } else {
                        tally.connect_failures += 1;
                    }
                    tally.example(format!("{}: {why}", bot.name));
                }
                failures += 1;
                Duration::from_secs(RETRY[(failures - 1).min(RETRY.len() - 1)])
            }
        };
        // Still follows orders while away.
        let until = tokio::time::Instant::now() + wait;
        loop {
            tokio::select! {
                () = sleep_until(until) => break,
                command = bot.commands.recv() => match command {
                    None | Some(Command::Quit) => return,
                    Some(Command::Talk(talk)) => bot.talk = talk,
                    Some(Command::Join(channel)) => bot.wanted = Some(channel),
                    Some(Command::Share(sharing)) => bot.sharing = sharing,
                    Some(Command::Watch(watching)) => bot.watching = watching,
                    Some(Command::Create { reply, .. }) => {
                        let _ = reply.send(Err("not connected".into()));
                    }
                    Some(Command::Away(_)) => {}
                },
            }
        }
    }
}

struct Connection {
    ws: Ws,
    session: SessionId,
    rtc: Rtc,
    udp: UdpSocket,
    local: SocketAddr,
    mic: Mid,
    /// Where the sound of the screen goes out.
    sound: Mid,
    /// Where the sound of screens comes in apart from voices, if the server offered that.
    screen_mids: Vec<Mid>,
    connected: bool,
    channel: ChannelId,
    channels: HashSet<ChannelId>,
    /// A temporary channel asked for; answered when the server moves us.
    creating: Option<oneshot::Sender<Result<ChannelId, String>>>,
    /// Talking until, or silent until.
    talking: Option<Instant>,
    quiet: Instant,
    start_of_talkspurt: bool,
    frames: u32,
    /// Last sequence number and arrival of each speaker heard.
    heard: HashMap<u16, (u32, Instant)>,
    /// The same for the sound of screens.
    screen_heard: HashMap<u16, (u32, Instant)>,
}

impl Connection {
    async fn open(bot: &mut Bot) -> Result<Self> {
        let shared = bot.shared.clone();
        let mut ws = shared.target.websocket().await.context("connect")?;
        let (nonce, server_id, bound) = match next(&mut ws).await? {
            ServerMessage::Challenge { nonce, server_id, bound } => (nonce, server_id, bound),
            other => bail!("expected a challenge, got {other:?}"),
        };
        let identity = {
            use aws_lc_rs::signature::KeyPair;
            use base64::Engine;
            use base64::engine::general_purpose::STANDARD;
            let key = profile_key(&bot.name);
            let seen =
                (bound && !shared.target.key.is_empty()).then(|| openspeak_protocol::SeenServer {
                    key: shared.target.key.clone(),
                    host: String::new(),
                });
            let message = match &seen {
                Some(seen) => openspeak_protocol::bound_login_message(&nonce, &server_id, seen),
                None => openspeak_protocol::login_message(&nonce, &server_id),
            };
            openspeak_protocol::Identity {
                public_key: STANDARD.encode(key.public_key().as_ref()),
                signature: STANDARD.encode(key.sign(message.as_bytes()).as_ref()),
                server: seen,
            }
        };
        let hello = ClientMessage::Hello {
            nickname: bot.name.clone(),
            password: shared.password.clone(),
            identity: Some(identity),
            account_password: None,
            bot_key: None,
            h264: false,
        };
        ws.send(Message::text(encode(&hello))).await?;
        let (session, channels, mut channel, screen_sound_slots) = match next(&mut ws).await? {
            ServerMessage::Welcome { session_id, channels, users, screen_sound_slots, .. } => {
                let me = users.iter().find(|u| u.session_id == session_id);
                let channel = me.map(|u| u.channel_id).context("not in the user list")?;
                let channels: HashSet<_> = channels.iter().map(|c| c.id).collect();
                let apart = if shared.screen_sound_apart { screen_sound_slots } else { 0 };
                (session_id, channels, channel, apart)
            }
            ServerMessage::Error { code, message, .. } => {
                shared.tally().error(format!("{code:?}"));
                bail!("refused: {code:?}: {message}")
            }
            other => bail!("expected welcome, got {other:?}"),
        };

        let ip = local_ip_towards(shared.target.address).await?;
        let udp = UdpSocket::bind((ip, 0)).await?;
        let local = udp.local_addr()?;
        let mut rtc = Rtc::builder()
            .set_rtp_mode(true)
            .clear_codecs()
            .enable_opus(true, false)
            .build(Instant::now());
        rtc.add_local_candidate(Candidate::host(local, "udp")?);
        let mut sdp = rtc.sdp_api();
        let mic = sdp.add_media(MediaKind::Audio, Direction::SendOnly, None, None, None);
        let sound = sdp.add_media(MediaKind::Audio, Direction::SendOnly, None, None, None);
        // Those for the sound of screens first, then those for voices.
        let screen_mids: Vec<_> = (0..screen_sound_slots)
            .map(|_| sdp.add_media(MediaKind::Audio, Direction::RecvOnly, None, None, None))
            .collect();
        for _ in 0..shared.slots {
            sdp.add_media(MediaKind::Audio, Direction::RecvOnly, None, None, None);
        }
        let (offer, pending) = sdp.apply().context("no offer")?;
        ws.send(Message::text(encode(&ClientMessage::MediaOffer {
            sdp: offer.to_sdp_string(),
            screen_sound_slots,
        })))
        .await?;
        let answer = loop {
            match next(&mut ws).await? {
                ServerMessage::MediaAnswer { sdp } => break sdp,
                ServerMessage::Error { code, message, .. } => bail!("media: {code:?}: {message}"),
                ServerMessage::UserMoved { session_id, channel_id } if session_id == session => {
                    channel = channel_id;
                }
                _ => {}
            }
        };
        rtc.sdp_api().accept_answer(pending, SdpAnswer::from_sdp_string(&answer)?)?;

        shared.roster()[bot.index] =
            Member { session: Some(session), channel: Some(channel), ..Member::default() };
        let now = Instant::now();
        let mut connection = Self {
            ws,
            session,
            rtc,
            udp,
            local,
            mic,
            sound,
            screen_mids,
            connected: false,
            channel,
            channels,
            creating: None,
            talking: None,
            quiet: now + Duration::from_millis(bot.rng.below(5000)),
            start_of_talkspurt: true,
            frames: 0,
            heard: HashMap::new(),
            screen_heard: HashMap::new(),
        };
        let mut buf = vec![0; 2048];
        while !connection.connected {
            let wake = connection.drive(bot)?;
            tokio::select! {
                received = connection.udp.recv_from(&mut buf) => {
                    let (len, from) = received?;
                    connection.receive(&buf[..len], from)?;
                }
                () = sleep_until(wake.into()) => {
                    connection.rtc.handle_input(Input::Timeout(Instant::now()))?;
                }
            }
        }
        shared.roster()[bot.index].media = true;
        if let Some(wanted) = bot.wanted.filter(|w| *w != channel) {
            if connection.channels.contains(&wanted) {
                connection.join(bot, wanted).await?;
            } else {
                bot.wanted = None;
            }
        }
        if bot.sharing {
            connection.share(bot, true).await?;
        }
        if bot.watching {
            connection.watch(bot, true).await?;
        }
        Ok(connection)
    }

    async fn serve(&mut self, bot: &mut Bot) -> End {
        match self.serve_inner(bot).await {
            Ok(end) => end,
            Err(e) => End::Lost(format!("{e:#}")),
        }
    }

    async fn serve_inner(&mut self, bot: &mut Bot) -> Result<End> {
        let mut ticker = tokio::time::interval(FRAME);
        ticker.set_missed_tick_behavior(MissedTickBehavior::Burst);
        let mut buf = vec![0; 2048];
        loop {
            let wake = self.drive(bot)?;
            tokio::select! {
                received = self.udp.recv_from(&mut buf) => {
                    // Windows reports an ICMP "port unreachable" of an earlier send here.
                    if let Ok((len, from)) = received {
                        self.receive(&buf[..len], from)?;
                    }
                }
                () = sleep_until(wake.into()) => {
                    self.rtc.handle_input(Input::Timeout(Instant::now()))?;
                }
                message = self.ws.next() => match message {
                    Some(Ok(Message::Text(text))) => {
                        // Types this version does not know are ignored, as by real clients.
                        if let Ok(message) = decode(&text) {
                            self.on_message(bot, message);
                        }
                    }
                    Some(Ok(Message::Close(_))) | None => return Ok(End::Lost("closed".into())),
                    Some(Ok(_)) => {}
                    Some(Err(e)) => return Ok(End::Lost(format!("WebSocket: {e}"))),
                },
                due = ticker.tick() => {
                    let late = Instant::now().saturating_duration_since(due.into_std());
                    self.tick(bot, late);
                }
                command = bot.commands.recv() => match command {
                    None | Some(Command::Quit) => return Ok(End::Quit),
                    Some(Command::Talk(talk)) => bot.talk = talk,
                    Some(Command::Join(channel)) => {
                        bot.wanted = Some(channel);
                        self.join(bot, channel).await?;
                    }
                    Some(Command::Create { name, reply }) => {
                        let create =
                            ClientMessage::CreateChannel { name, temporary: true, parent_id: None };
                        self.moving(bot);
                        self.ws.send(Message::text(encode(&create))).await?;
                        self.creating = Some(reply);
                    }
                    Some(Command::Share(sharing)) => {
                        bot.sharing = sharing;
                        self.share(bot, sharing).await?;
                    }
                    Some(Command::Watch(watching)) => {
                        bot.watching = watching;
                        self.watch(bot, watching).await?;
                    }
                    Some(Command::Away(wait)) => return Ok(End::Away(wait)),
                },
            }
        }
    }

    async fn close(&mut self, bot: &Bot) {
        bot.shared.roster()[bot.index].media = false;
        let _ = timeout(Duration::from_secs(2), self.ws.close(None)).await;
    }

    fn moving(&self, bot: &Bot) {
        bot.shared.roster()[bot.index].moved = Some(Instant::now());
    }

    async fn join(&mut self, bot: &Bot, channel: ChannelId) -> Result<()> {
        if channel == self.channel {
            return Ok(());
        }
        self.moving(bot);
        self.ws.send(Message::text(encode(&ClientMessage::join(channel)))).await?;
        Ok(())
    }

    async fn share(&mut self, bot: &Bot, sharing: bool) -> Result<()> {
        bot.shared.roster()[bot.index].sharing = sharing;
        self.ws.send(Message::text(encode(&ClientMessage::SetSharing { sharing }))).await?;
        Ok(())
    }

    /// Everybody sharing in the channel now, as many as can be watched.
    async fn watch(&mut self, bot: &Bot, watching: bool) -> Result<()> {
        let sharers: Vec<_> = if watching {
            let roster = bot.shared.roster();
            roster
                .iter()
                .enumerate()
                .filter(|(i, m)| *i != bot.index && m.sharing && m.channel == Some(self.channel))
                .filter_map(|(_, m)| m.session)
                .take(MAX_WATCHED)
                .collect()
        } else {
            Vec::new()
        };
        bot.shared.roster()[bot.index].watching = watching;
        let watch =
            ClientMessage::Watch { session_id: None, session_ids: Some(sharers), sound: watching };
        self.ws.send(Message::text(encode(&watch))).await?;
        Ok(())
    }

    fn on_message(&mut self, bot: &mut Bot, message: ServerMessage) {
        match message {
            ServerMessage::UserMoved { session_id, channel_id } if session_id == self.session => {
                self.channel = channel_id;
                {
                    let mut roster = bot.shared.roster();
                    let me = &mut roster[bot.index];
                    me.channel = Some(channel_id);
                    me.moved = Some(Instant::now());
                }
                if let Some(reply) = self.creating.take() {
                    bot.wanted = Some(channel_id);
                    let _ = reply.send(Ok(channel_id));
                }
            }
            ServerMessage::ChannelCreated { channel } => {
                self.channels.insert(channel.id);
            }
            ServerMessage::ChannelRemoved { channel_id } => {
                self.channels.remove(&channel_id);
            }
            ServerMessage::Error { code, message, .. } => {
                let mut tally = bot.shared.tally();
                tally.error(format!("{code:?}"));
                tally.example(format!("{}: {code:?}: {message}", bot.name));
                drop(tally);
                if let Some(reply) = self.creating.take() {
                    let _ = reply.send(Err(format!("{code:?}")));
                }
            }
            _ => {}
        }
    }

    /// Lets str0m send what it has and handles what it received. Returns when it wants to be
    /// woken up next.
    fn drive(&mut self, bot: &mut Bot) -> Result<Instant> {
        loop {
            if !self.rtc.is_alive() {
                bail!("media connection ended");
            }
            match self.rtc.poll_output()? {
                Output::Timeout(at) => return Ok(at),
                Output::Transmit(t) => {
                    // UDP may fail; ICE notices if the path is really gone.
                    let _ = self.udp.try_send_to(&t.contents, t.destination);
                }
                Output::Event(Event::Connected) => self.connected = true,
                Output::Event(Event::IceConnectionStateChange(
                    str0m::IceConnectionState::Disconnected,
                )) => bail!("ICE disconnected"),
                Output::Event(Event::RtpPacket(packet)) => self.heard(bot, &packet),
                Output::Event(_) => {}
            }
        }
    }

    fn receive(&mut self, data: &[u8], from: SocketAddr) -> Result<()> {
        let Ok(receive) = Receive::new(Protocol::Udp, from, self.local, data) else {
            return Ok(());
        };
        self.rtc.handle_input(Input::Receive(Instant::now(), receive))?;
        Ok(())
    }

    fn heard(&mut self, bot: &Bot, packet: &RtpPacket) {
        let now = Instant::now();
        let shared = &bot.shared;
        let screen = packet.header.csrc_count == 2 && packet.header.csrc[1] == SCREEN_SOUND;
        let mid = self.rtc.direct_api().stream_rx(&packet.header.ssrc).map(|s| s.mid());
        let apart = mid.is_some_and(|m| self.screen_mids.contains(&m));
        let Some(stamp) = Stamp::read(&packet.payload).filter(|s| s.run == shared.run) else {
            shared.tally().foreign += 1;
            return;
        };
        let delay = Duration::from_micros(shared.micros(now).saturating_sub(stamp.sent_us));
        let (named, me) = {
            let roster = shared.roster();
            (roster.get(usize::from(stamp.speaker)).and_then(|m| m.session), roster[bot.index])
        };
        let source = (packet.header.csrc_count > 0).then(|| packet.header.csrc[0]);

        let mut tally = shared.tally();
        if apart && !screen {
            tally.misplaced += 1;
            tally.example(format!("{} got voice where only the sound of screens goes", bot.name));
        }
        if screen {
            tally.screen_apart += u64::from(apart);
        } else {
            tally.delay.add(delay);
        }
        if named.is_some() && source != named {
            tally.wrong_source += 1;
            tally.example(format!(
                "{} got packet of {} from source {source:?}, expected {named:?}",
                bot.name,
                nickname(stamp.speaker.into())
            ));
        }
        let heard = if screen { &mut self.screen_heard } else { &mut self.heard };
        match heard.get(&stamp.speaker) {
            Some(&(last, _)) if stamp.seq == last => tally.duplicates += 1,
            Some(&(last, _)) if stamp.seq < last => tally.reordered += 1,
            Some(&(last, at)) => {
                // A gap after a moment of nothing is a pause or a lost slot, not loss.
                if now.saturating_duration_since(at) < Duration::from_secs(1) {
                    tally.gaps += u64::from(stamp.seq - last - 1);
                }
            }
            None => {}
        }
        if heard.get(&stamp.speaker).is_none_or(|&(last, _)| stamp.seq > last) {
            heard.insert(stamp.speaker, (stamp.seq, now));
        }
        let settled = Duration::from_millis(stamp.settled_ms.into()) >= SETTLE && me.settled(now);
        if !settled {
            tally.unsettled += 1;
        } else if stamp.channel == self.channel {
            if screen {
                tally.screen_received += 1;
            } else {
                tally.received += 1;
            }
        } else {
            tally.leaks += 1;
            tally.example(format!(
                "{} in channel {} heard {} from channel {}",
                bot.name,
                self.channel,
                nickname(stamp.speaker.into()),
                stamp.channel
            ));
        }
    }

    /// Every 20 ms: plays the sound of the screen if sharing, and talks or not.
    fn tick(&mut self, bot: &mut Bot, late: Duration) {
        let now = Instant::now();
        self.frames = self.frames.wrapping_add(1);
        if bot.sharing {
            self.play_screen_sound(bot, now);
        }
        let talking = match bot.talk {
            Talk::Silent => false,
            Talk::Always => true,
            Talk::Human => match self.talking {
                Some(until) if now >= until => {
                    self.talking = None;
                    self.quiet = now + Duration::from_millis(2000 + bot.rng.below(8000));
                    false
                }
                Some(_) => true,
                None if now >= self.quiet => {
                    self.talking = Some(now + Duration::from_millis(1000 + bot.rng.below(5000)));
                    true
                }
                None => false,
            },
        };
        if !talking {
            self.start_of_talkspurt = true;
            return;
        }

        let shared = bot.shared.clone();
        let (expected, settled_ms) = {
            let roster = shared.roster();
            let me = roster[bot.index];
            let since = me.moved.map_or(Duration::MAX, |m| now.saturating_duration_since(m));
            let expected = if me.settled(now) {
                roster
                    .iter()
                    .enumerate()
                    .filter(|(i, m)| {
                        *i != bot.index
                            && m.media
                            && m.channel == Some(self.channel)
                            && m.settled(now)
                    })
                    .count()
            } else {
                0
            };
            (expected as u64, since.as_millis().min(u128::from(u16::MAX)) as u16)
        };
        let stamp = Stamp {
            run: shared.run,
            speaker: bot.index as u16,
            channel: self.channel,
            settled_ms,
            seq: bot.seq,
            sent_us: shared.micros(Instant::now()),
        };
        bot.seq += 1;
        let packet = RtpWrite::new(
            OPUS_PAYLOAD_TYPE.into(),
            u64::from(bot.seq).into(),
            self.frames.wrapping_mul(960),
            now,
            stamp.packet(),
        )
        .marker(std::mem::take(&mut self.start_of_talkspurt));
        let mut api = self.rtc.direct_api();
        let Some(stream) = api.stream_tx_by_mid(self.mic, None) else { return };
        stream.write_rtp(packet);
        let _ = self.rtc.handle_input(Input::Timeout(Instant::now()));

        let mut tally = shared.tally();
        tally.sent += 1;
        tally.expected += expected;
        tally.timer_late.add(late);
    }
}

impl Connection {
    /// One packet of the sound of the screen, which never stops.
    fn play_screen_sound(&mut self, bot: &mut Bot, now: Instant) {
        let shared = bot.shared.clone();
        let (expected, settled_ms) = {
            let roster = shared.roster();
            let me = roster[bot.index];
            let since = me.moved.map_or(Duration::MAX, |m| now.saturating_duration_since(m));
            let expected = if me.settled(now) {
                roster
                    .iter()
                    .enumerate()
                    .filter(|(i, m)| {
                        *i != bot.index
                            && m.media
                            && m.watching
                            && m.channel == Some(self.channel)
                            && m.settled(now)
                    })
                    .count()
            } else {
                0
            };
            (expected as u64, since.as_millis().min(u128::from(u16::MAX)) as u16)
        };
        let stamp = Stamp {
            run: shared.run,
            speaker: bot.index as u16,
            channel: self.channel,
            settled_ms,
            seq: bot.screen_seq,
            sent_us: shared.micros(now),
        };
        bot.screen_seq += 1;
        let packet = RtpWrite::new(
            OPUS_PAYLOAD_TYPE.into(),
            u64::from(bot.screen_seq).into(),
            self.frames.wrapping_mul(960),
            now,
            stamp.packet(),
        );
        let mut api = self.rtc.direct_api();
        let Some(stream) = api.stream_tx_by_mid(self.sound, None) else { return };
        stream.write_rtp(packet);
        let _ = self.rtc.handle_input(Input::Timeout(Instant::now()));
        let mut tally = shared.tally();
        tally.screen_sent += 1;
        tally.screen_expected += expected;
    }
}

async fn next(ws: &mut Ws) -> Result<ServerMessage> {
    loop {
        match timeout(CONNECT_TIMEOUT, ws.next()).await.map_err(|_| anyhow!("server silent"))? {
            Some(Ok(Message::Text(text))) => return Ok(decode(&text)?),
            Some(Ok(Message::Close(_))) | None => bail!("closed"),
            Some(Ok(_)) => {}
            Some(Err(e)) => return Err(e.into()),
        }
    }
}

/// The address of this machine that the way to `server` starts from.
async fn local_ip_towards(server: SocketAddr) -> Result<IpAddr> {
    let probe = UdpSocket::bind((IpAddr::from([0, 0, 0, 0]), 0)).await?;
    probe.connect(server).await?;
    Ok(probe.local_addr()?.ip())
}
