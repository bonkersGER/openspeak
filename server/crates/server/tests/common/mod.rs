//! A server and clients over real sockets: WebSocket signaling, ICE, DTLS and SRTP.
#![allow(dead_code)] // Every test file uses a different part.

use std::net::{Ipv4Addr, SocketAddr};
use std::time::{Duration, Instant};

use futures_util::{SinkExt, StreamExt};
use openspeak_protocol::{
    ClientMessage, ErrorCode, H264_PAYLOAD_TYPE, OPUS_PAYLOAD_TYPE, PRIORITY, SCREEN_SOUND,
    ServerMessage, SessionId, VP9_PAYLOAD_TYPE, WHISPERED, decode, encode,
};
use openspeak_server::{Config, FileRelay, app, store::Store};
use str0m::change::SdpAnswer;
use str0m::format::{Codec, FormatParams};
use str0m::media::{Direction, Frequency, MediaKind, Mid};
use str0m::net::{Protocol, Receive};
use str0m::rtp::RtpWrite;
use str0m::{Candidate, Event, Input, Output, Rtc};
use tokio::net::{TcpListener, TcpStream, UdpSocket};
use tokio::time::timeout;
use tokio_tungstenite::{WebSocketStream, tungstenite::Message};

pub trait Io: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin + Send {}
impl<T: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin + Send> Io for T {}

pub const WAIT: Duration = Duration::from_secs(10);
pub const LOBBY: u32 = 1;
pub const TALK: u32 = 2;
/// Where users who are away go, without a database.
pub const AFK: u32 = 3;

pub async fn start_server(password: Option<&str>) -> SocketAddr {
    start_server_with(password, None).await
}

pub async fn start_server_with(password: Option<&str>, store: Option<Store>) -> SocketAddr {
    start_server_config(password, store, |_| {}).await
}

/// Lets a test change the configuration before the server starts.
pub async fn start_server_config(
    password: Option<&str>,
    store: Option<Store>,
    change: impl FnOnce(&mut Config),
) -> SocketAddr {
    let udp = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let media_addr = udp.local_addr().unwrap();
    let files = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let mut config = Config {
        name: "test".into(),
        channels: vec!["Lobby".into(), "Talk".into(), "AFK".into()],
        afk_channel: Some("AFK".into()),
        password: password.map(Into::into),
        max_users: 8,
        max_per_person: 5,
        max_per_address: 0,
        max_screen_kbps: 1000,
        store,
        trusted_proxies: vec![],
        admin_from: vec![],
        files: Some(FileRelay {
            advertised: files.local_addr().unwrap(),
            socket: files,
            ports: None,
        }),
        discovery: None,
        metrics_token: None,
        icon_search: true,
        tls: None,
        public_hosts: vec![],
        refuse_old_logins: false,
        web_client: true,
        hsts: false,
        stats_interval: std::time::Duration::from_secs(10),
    };
    change(&mut config);
    let tls = config.tls.clone();
    let app = app(config, udp, media_addr).await.unwrap();
    let app = app.into_make_service_with_connect_info::<SocketAddr>();
    if tls.is_some() {
        // As the real server does it, and on every address, so that tests can also come from
        // another one than this machine's loopback.
        let handle = axum_server::Handle::<SocketAddr>::new();
        let server = axum_server::bind((Ipv4Addr::UNSPECIFIED, 0).into());
        let server = openspeak_server::tls::close_silent(server)
            .acceptor(openspeak_server::tls::Acceptor::new(tls, vec![]))
            .handle(handle.clone());
        tokio::spawn(async move { server.serve(app).await.unwrap() });
        let port = handle.listening().await.unwrap().port();
        return (Ipv4Addr::LOCALHOST, port).into();
    }
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let addr = listener.local_addr().unwrap();
    tokio::spawn(async move { axum::serve(listener, app).await.unwrap() });
    addr
}

/// Nobody but the user the server runs as can read the file, besides administrators.
pub fn assert_private(path: &std::path::Path) {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let mode = std::fs::metadata(path).unwrap().permissions().mode();
        assert_eq!(mode & 0o777, 0o600, "{}: {mode:o}", path.display());
    }
    // An (I) marks what comes from the folder, whatever that lets others do.
    #[cfg(windows)]
    {
        let shown = std::process::Command::new("icacls").arg(path).output().unwrap();
        let rights = String::from_utf8_lossy(&shown.stdout);
        assert!(shown.status.success() && !rights.contains("(I)"), "{rights}");
        assert!((2..=3).contains(&rights.matches(":(F)").count()), "{rights}");
    }
}

pub struct Signaling {
    ws: WebSocketStream<Box<dyn Io>>,
    /// From the server's challenge.
    pub nonce: String,
    pub server_id: String,
    /// Whether the server asks which certificate we see.
    pub bound: bool,
    /// What we say to that: nothing, as clients from before 0.1.31, unless a test sets it.
    pub seen: Option<openspeak_protocol::SeenServer>,
    /// Says in the hello that this client can show H.264.
    pub h264: bool,
}

/// The same name gives the same profile, as people keep theirs.
pub fn profile_key(nickname: &str) -> aws_lc_rs::signature::Ed25519KeyPair {
    use aws_lc_rs::digest::{SHA256, digest};
    let seed = digest(&SHA256, format!("test profile {nickname}").as_bytes());
    aws_lc_rs::signature::Ed25519KeyPair::from_seed_unchecked(seed.as_ref()).unwrap()
}

impl Signaling {
    pub async fn open(server: SocketAddr) -> Self {
        Self::open_from(server, None).await
    }

    /// As if from another address, for a server that trusts this one as its proxy.
    pub async fn open_from(server: SocketAddr, address: Option<&str>) -> Self {
        use tokio_tungstenite::tungstenite::client::IntoClientRequest;
        let mut request = format!("ws://{server}/ws").into_client_request().unwrap();
        if let Some(address) = address {
            request.headers_mut().insert("x-forwarded-for", address.parse().unwrap());
        }
        let stream: Box<dyn Io> = Box::new(TcpStream::connect(server).await.unwrap());
        Self::over(tokio_tungstenite::client_async(request, stream).await.unwrap().0).await
    }

    /// On a connection made by the test, such as an encrypted one.
    pub async fn over(ws: WebSocketStream<Box<dyn Io>>) -> Self {
        let mut this = Self {
            ws,
            nonce: String::new(),
            server_id: String::new(),
            bound: false,
            seen: None,
            h264: false,
        };
        match this.recv().await {
            Some(ServerMessage::Challenge { nonce, server_id, bound }) => {
                this.bound = bound;
                this.nonce = nonce;
                this.server_id = server_id;
            }
            other => panic!("expected a challenge, got {other:?}"),
        }
        this
    }

    /// What a profile with this key sends to log in here.
    pub fn identity(
        &self,
        key: &aws_lc_rs::signature::Ed25519KeyPair,
    ) -> openspeak_protocol::Identity {
        use aws_lc_rs::signature::KeyPair;
        use base64::Engine;
        use base64::engine::general_purpose::STANDARD;
        let (nonce, id) = (&self.nonce, &self.server_id);
        let message = match &self.seen {
            Some(seen) => openspeak_protocol::bound_login_message(nonce, id, seen),
            None => openspeak_protocol::login_message(nonce, id),
        };
        openspeak_protocol::Identity {
            public_key: STANDARD.encode(key.public_key().as_ref()),
            signature: STANDARD.encode(key.sign(message.as_bytes()).as_ref()),
            server: self.seen.clone(),
        }
    }

    pub async fn send(&mut self, message: &ClientMessage) {
        self.ws.send(Message::text(encode(message))).await.unwrap();
    }

    /// Text as it is, for messages a current client would not send.
    pub async fn send_raw(&mut self, text: &str) {
        self.ws.send(Message::text(text.to_owned())).await.unwrap();
    }

    /// A packet of Opus, the way bots send sound.
    pub async fn send_sound(&mut self, packet: &[u8]) {
        self.ws.send(Message::binary(packet.to_vec())).await.unwrap();
    }

    pub async fn recv(&mut self) -> Option<ServerMessage> {
        loop {
            match timeout(WAIT, self.ws.next()).await.expect("server went silent")?.ok()? {
                Message::Text(text) => return Some(decode(&text).unwrap()),
                Message::Close(_) => return None,
                _ => {}
            }
        }
    }

    pub async fn recv_until<T>(&mut self, mut pick: impl FnMut(ServerMessage) -> Option<T>) -> T {
        loop {
            if let Some(found) = pick(self.recv().await.expect("connection closed")) {
                return found;
            }
        }
    }

    /// As the profile of this name.
    pub async fn login(&mut self, nickname: &str, password: Option<&str>) -> ServerMessage {
        self.profile_login(nickname, password, &profile_key(nickname)).await
    }

    pub async fn profile_login(
        &mut self,
        nickname: &str,
        password: Option<&str>,
        key: &aws_lc_rs::signature::Ed25519KeyPair,
    ) -> ServerMessage {
        let hello = ClientMessage::Hello {
            nickname: nickname.into(),
            password: password.map(Into::into),
            identity: Some(self.identity(key)),
            account_password: None,
            bot_key: None,
            h264: self.h264,
        };
        self.send(&hello).await;
        self.recv().await.unwrap()
    }

    pub async fn bot_login(&mut self, key: &str) -> ServerMessage {
        self.send(&ClientMessage::Hello {
            nickname: String::new(),
            password: None,
            identity: None,
            account_password: None,
            bot_key: Some(key.into()),
            h264: false,
        })
        .await;
        self.recv().await.unwrap()
    }

    pub async fn account_login(&mut self, name: &str, password: &str) -> ServerMessage {
        self.send(&ClientMessage::Hello {
            nickname: name.into(),
            password: None,
            identity: None,
            account_password: Some(password.into()),
            bot_key: None,
            h264: false,
        })
        .await;
        self.recv().await.unwrap()
    }

    pub async fn error(&mut self) -> ErrorCode {
        self.recv_until(|m| match m {
            ServerMessage::Error { code, .. } => Some(code),
            _ => None,
        })
        .await
    }
}

/// Received voice: who spoke and what.
pub type Heard = (SessionId, Vec<u8>);

pub struct Client {
    pub id: SessionId,
    pub ws: Signaling,
    rtc: Rtc,
    udp: UdpSocket,
    /// The payload type of Opus. Our clients always use the same, browsers their own.
    opus: u8,
    mic: Mid,
    sound: Mid,
    screen: Mid,
    camera: Mid,
    /// Where the sound of screens arrives apart from voices, if the server offered that.
    screen_sound_mids: Vec<Mid>,
    connected: bool,
    pub heard: Vec<Heard>,
    /// The sound of screens: whose and what.
    pub screen_heard: Vec<Heard>,
    /// How much of `screen_heard` came in the sections for it rather than among the voices.
    pub screen_heard_apart: usize,
    next_sound_seq: u64,
    /// How many of the packets heard so far were whispered.
    pub whispers: usize,
    /// How many were spoken with priority.
    pub priorities: usize,
    /// Marks what is said from now on as whispered, see `ClientMessage::SetWhisper`, or with
    /// `PRIORITY_SPEECH` as spoken with priority.
    pub whisper: Option<u32>,
    next_seq: u64,
    /// Packets of video received: whose, their sequence numbers and contents.
    pub seen: Vec<(SessionId, u64, Vec<u8>)>,
    /// For each packet in `seen`, the stream it came in: one for each section.
    pub seen_in: Vec<u32>,
    /// Packets of H.264 received, like `seen` but with the whole payload.
    pub seen_h264: Vec<(SessionId, u64, Vec<u8>)>,
    /// How often the server asked for a keyframe of the screen, and of the webcam.
    pub keyframes_wanted: usize,
    pub camera_keyframes_wanted: usize,
    next_frame: u64,
    next_camera_frame: u64,
}

impl Client {
    pub async fn connect(server: SocketAddr, nickname: &str) -> Self {
        let mut ws = Signaling::open(server).await;
        let welcome = ws.login(nickname, None).await;
        Self::start(ws, welcome).await
    }

    /// Like `connect`, by a client that says it can show H.264.
    pub async fn connect_h264(server: SocketAddr, nickname: &str) -> Self {
        let mut ws = Signaling::open(server).await;
        ws.h264 = true;
        let welcome = ws.login(nickname, None).await;
        Self::start(ws, welcome).await
    }

    /// Like `connect`, by a client from before the sound of screens had sections of its own.
    pub async fn connect_old(server: SocketAddr, nickname: &str) -> Self {
        let mut ws = Signaling::open(server).await;
        let welcome = ws.login(nickname, None).await;
        Self::start_as(ws, welcome, false, OPUS_PAYLOAD_TYPE).await
    }

    /// Like `connect`, by a browser that has another payload type for Opus.
    pub async fn connect_browser(server: SocketAddr, nickname: &str, opus: u8) -> Self {
        let mut ws = Signaling::open(server).await;
        let welcome = ws.login(nickname, None).await;
        Self::start_as(ws, welcome, false, opus).await
    }

    /// Sets up voice on a connection that has just been admitted.
    pub async fn start(ws: Signaling, welcome: ServerMessage) -> Self {
        Self::start_as(ws, welcome, true, OPUS_PAYLOAD_TYPE).await
    }

    /// `apart`: whether to receive the sound of screens apart from voices, if the server can.
    pub async fn start_as(
        mut ws: Signaling,
        welcome: ServerMessage,
        apart: bool,
        opus: u8,
    ) -> Self {
        let ServerMessage::Welcome { session_id: id, screen_sound_slots, .. } = welcome else {
            panic!("not welcome: {welcome:?}");
        };
        let screen_sound_slots = if apart { screen_sound_slots } else { 0 };

        let udp = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
        let mut config = Rtc::builder().set_rtp_mode(true).clear_codecs().enable_vp9(true);
        let format =
            FormatParams { min_p_time: Some(10), use_inband_fec: Some(true), ..Default::default() };
        let clock = Frequency::FORTY_EIGHT_KHZ;
        config.codec_config().add_config(opus.into(), None, Codec::Opus, clock, Some(2), format);
        config.codec_config().add_h264(H264_PAYLOAD_TYPE.into(), Some(103.into()), true, 0x64_0033);
        let mut rtc = config.build(Instant::now());
        rtc.add_local_candidate(Candidate::host(udp.local_addr().unwrap(), "udp").unwrap());
        let mut sdp = rtc.sdp_api();
        let mic = sdp.add_media(MediaKind::Audio, Direction::SendOnly, None, None, None);
        let sound = sdp.add_media(MediaKind::Audio, Direction::SendOnly, None, None, None);
        // Those for the sound of screens first, then those for voices.
        let screen_sound_mids: Vec<_> = (0..screen_sound_slots)
            .map(|_| sdp.add_media(MediaKind::Audio, Direction::RecvOnly, None, None, None))
            .collect();
        for _ in 0..2 {
            sdp.add_media(MediaKind::Audio, Direction::RecvOnly, None, None, None);
        }
        let screen = sdp.add_media(MediaKind::Video, Direction::SendOnly, None, None, None);
        let camera = sdp.add_media(MediaKind::Video, Direction::SendOnly, None, None, None);
        for _ in 0..openspeak_protocol::MAX_VIEWS {
            sdp.add_media(MediaKind::Video, Direction::RecvOnly, None, None, None);
        }
        let (offer, pending) = sdp.apply().unwrap();

        ws.send(&ClientMessage::MediaOffer { sdp: offer.to_sdp_string(), screen_sound_slots })
            .await;
        let answer = ws
            .recv_until(|m| match m {
                ServerMessage::MediaAnswer { sdp } => Some(sdp),
                ServerMessage::Error { message, .. } => panic!("{message}"),
                _ => None,
            })
            .await;
        // libdatachannel assigns incoming packets to tracks by these lines.
        assert!(answer.matches("a=ssrc:").count() >= 2, "{answer}");
        rtc.sdp_api().accept_answer(pending, SdpAnswer::from_sdp_string(&answer).unwrap()).unwrap();

        let mut client = Self {
            id,
            ws,
            rtc,
            udp,
            opus,
            mic,
            sound,
            screen,
            camera,
            screen_sound_mids,
            connected: false,
            heard: vec![],
            screen_heard: vec![],
            screen_heard_apart: 0,
            next_sound_seq: 500,
            whispers: 0,
            priorities: 0,
            whisper: None,
            next_seq: 1000,
            seen: vec![],
            seen_in: vec![],
            seen_h264: vec![],
            keyframes_wanted: 0,
            camera_keyframes_wanted: 0,
            next_frame: 100,
            next_camera_frame: 7000,
        };
        let deadline = Instant::now() + WAIT;
        while !client.connected {
            assert!(Instant::now() < deadline, "media did not connect");
            client.run_for(Duration::from_millis(10)).await;
        }
        client
    }

    pub async fn join(&mut self, channel_id: u32) {
        self.ws.send(&ClientMessage::join(channel_id)).await;
        self.await_own(|m| matches!(m, ServerMessage::UserMoved { .. })).await;
    }

    pub async fn set_state(&mut self, muted: bool, deafened: bool) {
        self.ws.send(&ClientMessage::SetState { muted, deafened, away: false }).await;
        self.await_own(|m| matches!(m, ServerMessage::UserState { .. })).await;
    }

    /// Returns the reason if the server refuses.
    pub async fn set_whisper(
        &mut self,
        id: u32,
        session_ids: &[SessionId],
        channel_ids: &[u32],
    ) -> Option<ErrorCode> {
        let (session_ids, channel_ids) = (session_ids.to_vec(), channel_ids.to_vec());
        self.ws.send(&ClientMessage::SetWhisper { id, session_ids, channel_ids }).await;
        // Asking for something impossible: the error comes after everything else.
        self.ws.send(&ClientMessage::join(99)).await;
        let first = self.ws.error().await;
        if first == ErrorCode::UnknownChannel {
            return None;
        }
        assert_eq!(self.ws.error().await, ErrorCode::UnknownChannel);
        Some(first)
    }

    pub async fn await_own(&mut self, matches: impl Fn(&ServerMessage) -> bool) {
        let me = self.id;
        self.ws
            .recv_until(|m| {
                let from = match &m {
                    ServerMessage::UserMoved { session_id, .. }
                    | ServerMessage::UserState { session_id, .. } => *session_id,
                    _ => return None,
                };
                (from == me && matches(&m)).then_some(())
            })
            .await;
    }

    pub fn speak(&mut self, payload: &[u8]) {
        let seq = self.next_seq;
        self.next_seq += 1;
        let timestamp = (seq * 960) as u32;
        let mut packet =
            RtpWrite::new(self.opus.into(), seq.into(), timestamp, Instant::now(), payload);
        if let Some(id) = self.whisper {
            packet = packet.csrc(&[id]);
        }
        let mut api = self.rtc.direct_api();
        api.stream_tx_by_mid(self.mic, None).unwrap().write_rtp(packet);
        self.rtc.handle_input(Input::Timeout(Instant::now())).unwrap();
    }

    /// Sends a packet of the sound of the own screen.
    pub fn play_screen_sound(&mut self, payload: &[u8]) {
        let seq = self.next_sound_seq;
        self.next_sound_seq += 1;
        let timestamp = (seq * 960) as u32;
        let packet =
            RtpWrite::new(self.opus.into(), seq.into(), timestamp, Instant::now(), payload);
        let mut api = self.rtc.direct_api();
        api.stream_tx_by_mid(self.sound, None).unwrap().write_rtp(packet);
        self.rtc.handle_input(Input::Timeout(Instant::now())).unwrap();
    }

    /// Sends one packet of video, with the VP9 header that keyframes or other pictures have.
    pub fn show(&mut self, keyframe: bool, content: &[u8]) {
        let seq = self.next_frame;
        self.next_frame += 1;
        let mut payload = vec![if keyframe { 0x0c } else { 0x4c }];
        payload.extend(content);
        let mut api = self.rtc.direct_api();
        api.stream_tx_by_mid(self.screen, None).unwrap().write_rtp(RtpWrite::new(
            VP9_PAYLOAD_TYPE.into(),
            seq.into(),
            (seq * 3000) as u32,
            Instant::now(),
            payload,
        ));
        self.rtc.handle_input(Input::Timeout(Instant::now())).unwrap();
    }

    /// Like `show`, for the webcam.
    pub fn show_camera(&mut self, keyframe: bool, content: &[u8]) {
        let seq = self.next_camera_frame;
        self.next_camera_frame += 1;
        let mut payload = vec![if keyframe { 0x0c } else { 0x4c }];
        payload.extend(content);
        let mut api = self.rtc.direct_api();
        api.stream_tx_by_mid(self.camera, None).unwrap().write_rtp(RtpWrite::new(
            VP9_PAYLOAD_TYPE.into(),
            seq.into(),
            (seq * 3000) as u32,
            Instant::now(),
            payload,
        ));
        self.rtc.handle_input(Input::Timeout(Instant::now())).unwrap();
    }

    /// Sends one packet of H.264: a whole NAL unit, which begins a keyframe if it is a
    /// sequence parameter set (type 7).
    pub fn show_h264(&mut self, nal: &[u8]) {
        let seq = self.next_frame;
        self.next_frame += 1;
        let mut api = self.rtc.direct_api();
        api.stream_tx_by_mid(self.screen, None).unwrap().write_rtp(RtpWrite::new(
            H264_PAYLOAD_TYPE.into(),
            seq.into(),
            (seq * 3000) as u32,
            Instant::now(),
            nal.to_vec(),
        ));
        self.rtc.handle_input(Input::Timeout(Instant::now())).unwrap();
    }

    pub async fn run_for(&mut self, duration: Duration) {
        let until = Instant::now() + duration;
        let mut buf = vec![0; 2048];
        loop {
            let wake = match self.rtc.poll_output().unwrap() {
                Output::Transmit(t) => {
                    self.udp.send_to(&t.contents, t.destination).await.unwrap();
                    continue;
                }
                Output::Event(Event::Connected) => {
                    self.connected = true;
                    continue;
                }
                Output::Event(Event::KeyframeRequest(r)) => {
                    if r.mid == self.camera {
                        self.camera_keyframes_wanted += 1;
                    } else {
                        assert_eq!(r.mid, self.screen);
                        self.keyframes_wanted += 1;
                    }
                    continue;
                }
                Output::Event(Event::RtpPacket(p))
                    if *p.header.payload_type == VP9_PAYLOAD_TYPE =>
                {
                    self.seen.push((p.header.csrc[0], *p.seq_no, p.payload[1..].to_vec()));
                    self.seen_in.push(*p.header.ssrc);
                    continue;
                }
                Output::Event(Event::RtpPacket(p))
                    if *p.header.payload_type == H264_PAYLOAD_TYPE =>
                {
                    self.seen_h264.push((p.header.csrc[0], *p.seq_no, p.payload.to_vec()));
                    continue;
                }
                Output::Event(Event::RtpPacket(p)) => {
                    // Anything else would be silence in a browser.
                    assert_eq!(*p.header.payload_type, self.opus);
                    let mid = self.rtc.direct_api().stream_rx(&p.header.ssrc).map(|s| s.mid());
                    let apart = mid.is_some_and(|m| self.screen_sound_mids.contains(&m));
                    let screen_sound = p.header.csrc_count == 2 && p.header.csrc[1] == SCREEN_SOUND;
                    assert!(!apart || screen_sound, "voice where only the sound of screens goes");
                    self.screen_heard_apart += usize::from(apart);
                    match p.header.csrc_count {
                        1 => {}
                        2 if p.header.csrc[1] == WHISPERED => self.whispers += 1,
                        2 if p.header.csrc[1] == PRIORITY => self.priorities += 1,
                        2 if p.header.csrc[1] == SCREEN_SOUND => {
                            self.screen_heard.push((p.header.csrc[0], p.payload.to_vec()));
                            continue;
                        }
                        _ => panic!("unexpected sources: {:?}", p.header),
                    }
                    self.heard.push((p.header.csrc[0], p.payload.to_vec()));
                    continue;
                }
                Output::Event(_) => continue,
                Output::Timeout(at) => at,
            };
            let now = Instant::now();
            if now >= until {
                return;
            }
            let local = self.udp.local_addr().unwrap();
            let wait = wake.min(until).saturating_duration_since(now);
            match timeout(wait, self.udp.recv_from(&mut buf)).await {
                Ok(Ok((len, from))) => {
                    let r = Receive::new(Protocol::Udp, from, local, &buf[..len]).unwrap();
                    self.rtc.handle_input(Input::Receive(Instant::now(), r)).unwrap();
                }
                _ => self.rtc.handle_input(Input::Timeout(Instant::now())).unwrap(),
            }
        }
    }
}

/// Lets `speaker` say `payload` and everybody listen, then returns what each heard.
pub async fn say<const N: usize>(
    speaker: &mut Client,
    payload: &[u8],
    listeners: [&mut Client; N],
) -> [Vec<Heard>; N] {
    speaker.speak(payload);
    speaker.run_for(Duration::from_millis(20)).await;
    let mut result = [const { Vec::new() }; N];
    for (i, l) in listeners.into_iter().enumerate() {
        l.run_for(Duration::from_millis(150)).await;
        result[i] = std::mem::take(&mut l.heard);
    }
    result
}
