//! One shard of the media plane: some of the WebRTC sessions, on a core of its own.
//!
//! What a session sends is checked by its shard: rate, size, rights, whispering. The shard then
//! decides who may hear it and passes it to every shard, itself included, and each puts it out
//! to its own listeners. Every shard knows every route, but who may hear a packet is decided once,
//! when it is spoken, so that moving to another channel at the same moment leaks nothing.

use std::collections::HashMap;
use std::net::SocketAddr;
use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering::Relaxed};
use std::time::{Duration, Instant};

use openspeak_protocol::{
    CAMERA, ChannelId, H264_PAYLOAD_TYPE, MAX_VIEWS, OPUS_PAYLOAD_TYPE, PRIORITY, PRIORITY_SPEECH,
    SCREEN_SOUND, SCREEN_SOUND_SLOTS, SessionId, VP9_PAYLOAD_TYPE, WHISPERED,
};
use str0m::change::SdpOffer;
use str0m::format::Codec;
use str0m::media::{Direction, KeyframeRequestKind, MediaKind, Mid};
use str0m::net::{Protocol, Receive};
use str0m::rtp::{RtpPacket, RtpWrite};
use str0m::{Candidate, Event, IceConnectionState, Input, Output, Rtc};
use tokio::net::UdpSocket;
use tokio::sync::{mpsc, oneshot};
use tracing::{debug, info};

use crate::bots::BotSound;
use crate::dispatch::Directory;
use crate::outbox::Outbox;
use crate::slots::{SlotMap, SourceId, Stretches, screen_sound_of, voice_of};
use crate::view::{View, starts_keyframe};
use crate::{MediaError, MediaEvent, MediaStats, Offer, Route, Whisper};

/// Upper bound on receive streams a client may negotiate.
const MAX_SLOTS: usize = 32;
/// The largest packet Opus can produce for one frame.
pub const MAX_OPUS_PAYLOAD: usize = 1275;
/// 10 ms frames make 100 packets per second; leave headroom for bursts.
const MAX_PACKETS_PER_SECOND: f64 = 120.0;
const PACKET_BURST: f64 = 60.0;
/// Clients keep packets small enough for every network.
const MAX_VIDEO_PAYLOAD: usize = 1300;
/// What UDP, SRTP and the like add to a packet, roughly.
const PACKET_OVERHEAD: usize = 50;
/// Keyframes are expensive, and one is enough for all who need it.
const KEYFRAME_INTERVAL: Duration = Duration::from_secs(1);
/// How often a shard asks the others for a keyframe of the same screen.
const KEYFRAME_ASK_INTERVAL: Duration = Duration::from_millis(250);
const CONNECT_TIMEOUT: Duration = Duration::from_secs(20);
/// Webcams need less than screens; this is their limit unless the screen's is lower.
const MAX_CAMERA_KBPS: u32 = 2500;
/// Addresses one session may send from in its life. Each stays known until the end, so that
/// somebody could fill the memory. A client has one, and another each time its network changes.
/// Beyond, new ones are not heard: somebody on the way may repeat a request of the client from
/// anywhere, which must not end the session. A client that really moved once more is lost after 15
/// seconds without a request from an address it is known at, and connects again.
const MAX_ADDRESSES: usize = 16;
/// Pieces of work handled in one turn before what they caused is sent.
const WORK_PER_TURN: usize = 64;

/// Changes from the control plane, in the order they were made.
pub enum ShardCommand {
    Connect { session: SessionId, offer: Offer, reply: oneshot::Sender<Result<String, MediaError>> },
    SetRoute { session: SessionId, route: Arc<Route> },
    Disconnect { session: SessionId },
    BotSound { session: SessionId, payload: Vec<u8> },
}

/// Everything else a shard is given.
pub enum Work {
    /// From a session of this shard.
    Datagram(Vec<u8>, SocketAddr),
    Sound(Arc<Sound>),
    Picture(Arc<Picture>),
    /// Somebody wants a keyframe of this screen or webcam ([`CAMERA`]).
    Keyframe(SessionId),
}

/// Who may hear a packet of sound, decided when it was spoken.
pub enum Audience {
    Channel(ChannelId),
    Whisper(Whisper),
    /// Those who watch the screen of the sender and want to hear it.
    Watchers,
}

/// A packet of voice or of the sound of a screen, checked and ready to be passed on.
pub struct Sound {
    from: SessionId,
    source: SourceId,
    audience: Audience,
    /// Spoken with priority: it takes a slot even if all are busy.
    priority: bool,
    /// CSRCs for the listeners.
    sources: Vec<u32>,
    stretch: u64,
    seq: u64,
    timestamp: u32,
    marker: bool,
    payload: Arc<[u8]>,
    received: Instant,
    /// Shards that have not yet sent their copies; the last one counts the time it took.
    pending: AtomicUsize,
}

/// A packet of a screen or a webcam, checked and ready to be passed on.
pub struct Picture {
    /// The session, with [`CAMERA`] for its webcam.
    sharer: SessionId,
    channel: ChannelId,
    payload_type: u8,
    seq: u64,
    timestamp: u32,
    marker: bool,
    keyframe_start: bool,
    payload: Arc<[u8]>,
    received: Instant,
}

/// How a shard reaches all shards.
pub struct Peers {
    pub work: Vec<mpsc::UnboundedSender<Work>>,
}

pub struct Shard {
    index: usize,
    socket: Arc<UdpSocket>,
    advertised: SocketAddr,
    max_screen_kbps: u32,
    directory: Arc<Directory>,
    shards: Peers,
    waiting: Arc<AtomicUsize>,
    peers: HashMap<SessionId, Peer>,
    /// Of every session, not only those of this shard. Kept apart from `peers`: a route may be
    /// set before media connects.
    routes: HashMap<SessionId, Arc<Route>>,
    /// Bots that send sound over their WebSocket instead of WebRTC.
    bots: HashMap<SessionId, BotSound>,
    events: mpsc::UnboundedSender<MediaEvent>,
    stats: Arc<MediaStats>,
    /// What is to be sent at the end of this turn of the loop.
    outbox: Outbox,
    /// Sessions that were given packets in this turn; they are driven once at its end.
    dirty: Vec<SessionId>,
    /// Who sent from where, so that a datagram need not be offered to every session.
    by_address: HashMap<SocketAddr, SessionId>,
    /// Sound passed on in this turn, to count how long it took once it is sent.
    forwarded: Vec<Arc<Sound>>,
    /// When this shard last asked for a keyframe of each screen.
    keyframes_asked: HashMap<SessionId, Instant>,
}

struct Peer {
    rtc: Rtc,
    /// The ICE user name of the answer, which new paths of the client ask for.
    ufrag: Option<String>,
    /// The payload type agreed on for Opus. Our clients offer [`OPUS_PAYLOAD_TYPE`], browsers choose
    /// their own: Firefox takes another one.
    opus: u8,
    /// Listed in [`Shard::dirty`].
    dirty: bool,
    slots: SlotMap,
    slot_mids: Vec<Mid>,
    /// How many of the first sections we send audio in are for the sound of screens.
    screen_sections: usize,
    /// Where the sound of watched screens goes, if the client offered such sections; otherwise
    /// it goes among the voices.
    screen_slots: SlotMap,
    screen_slot_mids: Vec<Mid>,
    wake_at: Instant,
    created: Instant,
    connected: bool,
    limiter: RateLimiter,
    stretches: Stretches,
    /// Where the screen of this client arrives.
    screen_mid: Option<Mid>,
    screen_limiter: RateLimiter,
    keyframe_requested: Option<Instant>,
    /// Where the webcam of this client arrives.
    camera_mid: Option<Mid>,
    camera_limiter: RateLimiter,
    camera_keyframe_requested: Option<Instant>,
    /// Where this client receives the screens of others, one in each.
    views: Vec<ViewSlot>,
    /// Where the voice of this client arrives, and the sound of its screen.
    mic_mid: Option<Mid>,
    sound_mid: Option<Mid>,
    sound_limiter: RateLimiter,
    sound_stretches: Stretches,
}

impl Peer {
    /// Whether this packet is a picture of the webcam rather than of the screen.
    fn is_camera(&mut self, packet: &RtpPacket) -> bool {
        let Some(camera) = self.camera_mid else { return false };
        let mut api = self.rtc.direct_api();
        api.stream_rx(&packet.header.ssrc).is_some_and(|s| s.mid() == camera)
    }

    /// Whether this packet is the sound of the screen rather than voice.
    fn is_screen_sound(&mut self, packet: &RtpPacket) -> bool {
        let Some(sound) = self.sound_mid else { return false };
        let mut api = self.rtc.direct_api();
        api.stream_rx(&packet.header.ssrc).is_some_and(|s| s.mid() == sound)
    }
}

struct ViewSlot {
    mid: Mid,
    view: View,
    /// Whose screen goes here. Kept while it is watched, so that the client can leave its
    /// window where it is.
    sharer: Option<SessionId>,
}

impl Peer {
    /// The view that `sharer` goes to, chosen now if it has none: one that is free, or that
    /// holds a screen not watched any more.
    fn view_for(&mut self, sharer: SessionId, watching: &[SessionId]) -> Option<&mut View> {
        let index = match self.views.iter().position(|v| v.sharer == Some(sharer)) {
            Some(index) => index,
            None => {
                let free = self
                    .views
                    .iter()
                    .position(|v| v.sharer.is_none_or(|s| !watching.contains(&s)))?;
                let slot = &mut self.views[free];
                slot.sharer = Some(sharer);
                slot.view.restart();
                free
            }
        };
        Some(&mut self.views[index].view)
    }

    /// Lets views go whose screen is not watched any more.
    fn forget_views(&mut self, watching: &[SessionId]) {
        for slot in &mut self.views {
            if slot.sharer.is_some_and(|s| !watching.contains(&s)) {
                slot.sharer = None;
                slot.view.restart();
            }
        }
    }
}

struct RateLimiter {
    per_second: f64,
    burst: f64,
    tokens: f64,
    updated: Instant,
}

impl RateLimiter {
    fn new(per_second: f64, burst: f64, now: Instant) -> Self {
        Self { per_second, burst, tokens: burst, updated: now }
    }

    /// For packets of voice.
    fn packets(now: Instant) -> Self {
        Self::new(MAX_PACKETS_PER_SECOND, PACKET_BURST, now)
    }

    /// For bytes of video. Encoders do not hit their target exactly, and lost packets are
    /// sent again, so there is some room above the limit.
    fn video(kbps: u32, now: Instant) -> Self {
        let per_second = f64::from(kbps) * 1000.0 / 8.0 * 1.5;
        Self::new(per_second, per_second * 2.0, now)
    }

    fn allow(&mut self, cost: f64, now: Instant) -> bool {
        let refill = now.saturating_duration_since(self.updated).as_secs_f64();
        self.tokens = (self.tokens + refill * self.per_second).min(self.burst);
        self.updated = now;
        if self.tokens < cost {
            return false;
        }
        self.tokens -= cost;
        true
    }
}

/// What every shard is started with.
pub struct ShardSetup {
    pub index: usize,
    pub socket: Arc<UdpSocket>,
    pub advertised: SocketAddr,
    pub max_screen_kbps: u32,
    pub directory: Arc<Directory>,
    pub shards: Peers,
    /// Datagrams in the queue of work, see `ShardInbox`.
    pub waiting: Arc<AtomicUsize>,
    pub events: mpsc::UnboundedSender<MediaEvent>,
    pub stats: Arc<MediaStats>,
}

impl Shard {
    pub fn new(setup: ShardSetup) -> Self {
        let ShardSetup {
            index,
            socket,
            advertised,
            max_screen_kbps,
            directory,
            shards,
            waiting,
            events,
            stats,
        } = setup;
        Self {
            index,
            socket,
            advertised,
            max_screen_kbps,
            directory,
            shards,
            waiting,
            peers: HashMap::new(),
            routes: HashMap::new(),
            bots: HashMap::new(),
            events,
            stats,
            outbox: Outbox::default(),
            dirty: Vec::new(),
            by_address: HashMap::new(),
            forwarded: Vec::new(),
            keyframes_asked: HashMap::new(),
        }
    }

    pub async fn run(
        mut self,
        mut commands: mpsc::UnboundedReceiver<ShardCommand>,
        mut work: mpsc::UnboundedReceiver<Work>,
    ) {
        loop {
            let wake_at = self
                .peers
                .values()
                .map(|p| p.wake_at)
                .chain(self.bots.values().filter_map(BotSound::due))
                .min()
                .unwrap_or_else(|| Instant::now() + Duration::from_secs(60));

            tokio::select! {
                // Route changes go first so that nobody is heard after leaving.
                biased;
                command = commands.recv() => match command {
                    Some(command) => self.handle_command(command),
                    None => return,
                },
                item = work.recv() => {
                    let Some(item) = item else { return };
                    self.handle_work(item);
                    for _ in 1..WORK_PER_TURN {
                        match work.try_recv() {
                            Ok(item) => self.handle_work(item),
                            Err(_) => break,
                        }
                    }
                }
                () = tokio::time::sleep_until(wake_at.into()) => {}
            }
            // Here instead of above, as that branch gets no turn while there is work all the time.
            if wake_at <= Instant::now() {
                self.handle_timeouts();
            }
            self.drive_dirty();
            self.outbox.send(&self.socket).await;
            for sound in self.forwarded.drain(..) {
                if sound.pending.fetch_sub(1, Relaxed) == 1 {
                    self.stats.forwarded(sound.received.elapsed().as_micros() as u64);
                }
            }
        }
    }

    fn handle_work(&mut self, item: Work) {
        match item {
            Work::Datagram(data, source) => {
                self.waiting.fetch_sub(1, Relaxed);
                self.handle_datagram(&data, source);
            }
            Work::Sound(sound) => self.play(sound),
            Work::Picture(picture) => self.show(&picture),
            Work::Keyframe(sharer) => self.request_keyframe(sharer, Instant::now()),
        }
    }

    /// Lets every session that was given packets in this turn put them out.
    fn drive_dirty(&mut self) {
        let now = Instant::now();
        let mut lost = Vec::new();
        for session in std::mem::take(&mut self.dirty) {
            let Some(peer) = self.peers.get_mut(&session) else { continue };
            peer.dirty = false;
            // str0m only releases queued packets once told that time has passed.
            if peer.rtc.handle_input(Input::Timeout(now)).is_err()
                || drive_listener(peer, &mut self.outbox, now).is_err()
            {
                lost.push(session);
            }
        }
        for session in lost {
            self.lose(session);
        }
    }

    fn handle_command(&mut self, command: ShardCommand) {
        match command {
            ShardCommand::Connect { session, offer, reply } => {
                let result = self.connect(session, &offer);
                let accepted = result.is_ok();
                if !self.peers.contains_key(&session) {
                    // Given to this shard for nothing.
                    self.directory.remove_session(session, None, &[]);
                }
                let _ = reply.send(result);
                if accepted {
                    self.drive(session, Instant::now());
                }
            }
            ShardCommand::SetRoute { session, route } => {
                let watching = route.watching.clone();
                let limit = self.screen_kbps_of(&route);
                let before = self.routes.insert(session, route);
                let old_limit = before.as_ref().map(|r| self.screen_kbps_of(r));
                let before = before.map(|r| r.watching.clone()).unwrap_or_default();
                if old_limit != Some(limit)
                    && let Some(peer) = self.peers.get_mut(&session)
                {
                    peer.screen_limiter = RateLimiter::video(limit, Instant::now());
                    peer.camera_limiter = RateLimiter::video(camera_kbps(limit), Instant::now());
                }
                if watching != before {
                    if let Some(peer) = self.peers.get_mut(&session) {
                        peer.forget_views(&watching);
                    }
                    // Each new one has to begin with a keyframe. Every shard hears of the
                    // route; the one with the sharer asks for it.
                    for sharer in watching.iter().filter(|s| !before.contains(s)) {
                        self.request_keyframe(*sharer, Instant::now());
                    }
                }
            }
            // Sound may still come in after the bot has left, and nothing would remove it.
            ShardCommand::BotSound { session, .. } if !self.routes.contains_key(&session) => {}
            ShardCommand::BotSound { session, payload } => {
                self.stats.packets_in.fetch_add(1, Relaxed);
                let now = Instant::now();
                if !self.bots.entry(session).or_default().push(payload, now) {
                    self.stats.packets_rejected.fetch_add(1, Relaxed);
                }
                self.play_bots(now);
            }
            ShardCommand::Disconnect { session } => {
                self.routes.remove(&session);
                self.bots.remove(&session);
                self.keyframes_asked.remove(&session);
                self.keyframes_asked.remove(&(session | CAMERA));
                if let Some(mut peer) = self.remove_peer(session) {
                    // Best effort goodbye; the client also sees the WebSocket close.
                    if peer.rtc.close().is_ok() {
                        let _ = drive_peer(&mut peer, &mut self.outbox, Instant::now());
                    }
                }
            }
        }
    }

    /// What the screen of the session with this route may use.
    fn screen_kbps_of(&self, route: &Route) -> u32 {
        if route.screen_kbps > 0 { route.screen_kbps } else { self.max_screen_kbps }
    }

    fn connect(&mut self, session: SessionId, offer: &Offer) -> Result<String, MediaError> {
        if self.peers.contains_key(&session) {
            return Err(MediaError::AlreadyConnected);
        }
        let invalid = |e: &dyn std::fmt::Display| MediaError::Offer(e.to_string());
        let now = Instant::now();

        let screen_sections = offer.screen_sound_slots.min(SCREEN_SOUND_SLOTS);
        let offer = SdpOffer::from_sdp_string(&offer.sdp).map_err(|e| invalid(&e))?;
        let screens = self.max_screen_kbps > 0;
        let mut config = Rtc::builder()
            .set_ice_lite(true)
            .set_rtp_mode(true)
            .clear_codecs()
            .enable_opus(true, false)
            .enable_vp9(screens);
        if screens {
            // High profile up to level 5.1, enough for 1440p at 60 frames per second. Clients
            // offer exactly this.
            let repair = H264_REPAIR_PAYLOAD_TYPE.into();
            config.codec_config().add_h264(H264_PAYLOAD_TYPE.into(), Some(repair), true, 0x64_0033);
        }
        let mut rtc = config.build(now);
        let candidate = Candidate::host(self.advertised, "udp").map_err(|e| invalid(&e))?;
        rtc.add_local_candidate(candidate);
        let answer = rtc.sdp_api().accept_offer(offer).map_err(|e| invalid(&e))?.to_sdp_string();
        let opus = rtc.codec_config().iter().find(|p| p.spec().codec == Codec::Opus);
        let opus = opus.map_or(OPUS_PAYLOAD_TYPE, |p| *p.pt());
        let ufrag =
            answer.lines().find_map(|l| l.trim().strip_prefix("a=ice-ufrag:")).map(str::to_owned);
        if let Some(ufrag) = &ufrag {
            self.directory.add_ufrag(self.index, ufrag.clone());
        }

        let limit =
            self.routes.get(&session).map_or(self.max_screen_kbps, |r| self.screen_kbps_of(r));
        self.peers.insert(
            session,
            Peer {
                rtc,
                ufrag,
                opus,
                dirty: false,
                slots: SlotMap::default(),
                slot_mids: Vec::new(),
                screen_sections,
                screen_slots: SlotMap::default(),
                screen_slot_mids: Vec::new(),
                wake_at: now,
                created: now,
                connected: false,
                limiter: RateLimiter::packets(now),
                stretches: Stretches::default(),
                screen_mid: None,
                screen_limiter: RateLimiter::video(limit, now),
                keyframe_requested: None,
                camera_mid: None,
                camera_limiter: RateLimiter::video(camera_kbps(limit), now),
                camera_keyframe_requested: None,
                views: Vec::new(),
                mic_mid: None,
                sound_mid: None,
                sound_limiter: RateLimiter::packets(now),
                sound_stretches: Stretches::default(),
            },
        );
        Ok(answer)
    }

    fn handle_datagram(&mut self, data: &[u8], source: SocketAddr) {
        let now = Instant::now();
        // The socket may be bound to a wildcard address, but ICE only knows the
        // advertised one, so that is what datagrams are said to have arrived at.
        let Ok(receive) = Receive::new(Protocol::Udp, source, self.advertised, data) else {
            return;
        };
        let input = Input::Receive(now, receive);
        let known = self.by_address.get(&source).copied();
        let session = match known
            .filter(|s| self.peers.get(s).is_some_and(|p| p.rtc.accepts(&input)))
        {
            Some(session) => session,
            None => {
                let Some((&session, _)) = self.peers.iter().find(|(_, p)| p.rtc.accepts(&input))
                else {
                    return;
                };
                if self.by_address.values().filter(|s| **s == session).count() >= MAX_ADDRESSES {
                    debug!(session, "too many addresses, not listening to {source}");
                    return;
                }
                self.by_address.insert(source, session);
                self.directory.add_address(self.index, source);
                session
            }
        };
        let Some(peer) = self.peers.get_mut(&session) else { return };
        if let Err(e) = peer.rtc.handle_input(input) {
            debug!(session, "media input rejected: {e}");
            self.lose(session);
            return;
        }
        self.drive(session, now);
    }

    fn handle_timeouts(&mut self) {
        let now = Instant::now();
        self.play_bots(now);
        let due: Vec<_> =
            self.peers.iter().filter(|(_, p)| p.wake_at <= now).map(|(id, _)| *id).collect();
        for session in due {
            let Some(peer) = self.peers.get_mut(&session) else { continue };
            let timed_out = !peer.connected && now - peer.created > CONNECT_TIMEOUT;
            if timed_out || peer.rtc.handle_input(Input::Timeout(now)).is_err() {
                self.lose(session);
            } else {
                self.drive(session, now);
            }
        }
    }

    /// Lets a session send what it has pending and forwards the voice it received.
    fn drive(&mut self, session: SessionId, now: Instant) {
        let Some(peer) = self.peers.get_mut(&session) else { return };
        let Ok(voice) = drive_peer(peer, &mut self.outbox, now) else {
            self.lose(session);
            return;
        };
        let opus = peer.opus;
        let packets: Vec<_> =
            voice.into_iter().map(|p| (peer.is_screen_sound(&p), peer.is_camera(&p), p)).collect();
        for (screen_sound, camera, packet) in packets {
            let payload_type = *packet.header.payload_type;
            if payload_type != opus && is_video(payload_type) {
                let source = if camera { session | CAMERA } else { session };
                self.forward_video(source, packet, now);
            } else if screen_sound {
                self.forward_screen_sound(session, packet, now);
            } else {
                self.forward(session, packet, now);
            }
        }
    }

    fn forward(&mut self, speaker: SessionId, packet: RtpPacket, received: Instant) {
        self.stats.packets_in.fetch_add(1, Relaxed);
        let Some(peer) = self.peers.get_mut(&speaker) else { return };
        if *packet.header.payload_type != peer.opus
            || packet.payload.is_empty()
            || packet.payload.len() > MAX_OPUS_PAYLOAD
            || !peer.limiter.allow(1.0, received)
        {
            self.stats.packets_rejected.fetch_add(1, Relaxed);
            return;
        }
        let header = &packet.header;
        let mark = (header.csrc_count > 0).then(|| header.csrc[0]);
        // Speaking with priority goes to the channel as well: no new stretch.
        let priority = mark == Some(PRIORITY_SPEECH);
        let whisper_id = mark.filter(|_| !priority);
        let Some(stretch) = peer.stretches.enter(whisper_id, *packet.seq_no) else { return };
        let voice = Voice {
            whisper_id,
            priority,
            stretch,
            seq: *packet.seq_no,
            timestamp: header.timestamp,
            marker: header.marker,
            payload: packet.payload,
        };
        self.deliver(speaker, voice, received);
    }

    /// Sends what bots have queued and is due.
    fn play_bots(&mut self, now: Instant) {
        let due: Vec<_> = self
            .bots
            .iter()
            .filter(|(_, b)| b.due().is_some_and(|at| at <= now))
            .map(|(id, _)| *id)
            .collect();
        for bot in due {
            while let Some(packet) = self.bots.get_mut(&bot).and_then(|b| b.next(now)) {
                let voice = Voice {
                    whisper_id: None,
                    priority: false,
                    stretch: packet.stretch,
                    seq: packet.seq,
                    timestamp: packet.timestamp,
                    marker: false,
                    payload: packet.payload.into(),
                };
                self.deliver(bot, voice, now);
            }
        }
    }

    /// Decides who may hear voice, then lets every shard pass it on.
    fn deliver(&mut self, speaker: SessionId, voice: Voice, received: Instant) {
        let Voice { whisper_id, priority, stretch, seq, timestamp, marker, payload } = voice;
        let Some(from) = self.routes.get(&speaker) else { return };
        let priority = priority && from.priority;
        // A whisper that is unknown or not allowed is heard by nobody.
        let audience = match whisper_id {
            Some(id) => match from.whisper.as_ref().filter(|w| w.id == id) {
                Some(whisper) => Audience::Whisper(whisper.clone()),
                None => return,
            },
            None if from.may_speak => Audience::Channel(from.channel),
            None => return,
        };
        let priority = priority && matches!(audience, Audience::Channel(_));
        let sources = match audience {
            Audience::Whisper(_) => vec![speaker, WHISPERED],
            _ if priority => vec![speaker, PRIORITY],
            _ => vec![speaker],
        };
        self.spread(Sound {
            from: speaker,
            source: voice_of(speaker),
            audience,
            priority,
            sources,
            stretch,
            seq,
            timestamp,
            marker,
            payload,
            received,
            pending: AtomicUsize::new(0),
        });
    }

    /// The sound of a shared screen, for those who watch it and want to hear it.
    fn forward_screen_sound(&mut self, sharer: SessionId, packet: RtpPacket, received: Instant) {
        let size = packet.payload.len();
        self.stats.screen_bytes_in.fetch_add(size as u64, Relaxed);
        let Some(peer) = self.peers.get_mut(&sharer) else { return };
        if *packet.header.payload_type != peer.opus
            || size == 0
            || size > MAX_OPUS_PAYLOAD
            || !peer.sound_limiter.allow(1.0, received)
            || !peer.screen_limiter.allow((size + PACKET_OVERHEAD) as f64, received)
        {
            self.stats.screen_packets_rejected.fetch_add(1, Relaxed);
            return;
        }
        if !self.routes.get(&sharer).is_some_and(|r| r.screen_sound) {
            return;
        }
        let Some(stretch) = peer.sound_stretches.enter(None, *packet.seq_no) else { return };
        self.spread(Sound {
            from: sharer,
            source: screen_sound_of(sharer),
            audience: Audience::Watchers,
            priority: false,
            sources: vec![sharer, SCREEN_SOUND],
            stretch,
            seq: *packet.seq_no,
            timestamp: packet.header.timestamp,
            marker: packet.header.marker,
            payload: packet.payload,
            received,
            pending: AtomicUsize::new(0),
        });
    }

    /// Gives sound to every shard, this one first.
    fn spread(&mut self, mut sound: Sound) {
        *sound.pending.get_mut() = self.shards.work.len();
        let sound = Arc::new(sound);
        for (i, shard) in self.shards.work.iter().enumerate() {
            if i != self.index {
                let _ = shard.send(Work::Sound(sound.clone()));
            }
        }
        self.play(sound);
    }

    /// Puts sound out to the listeners of this shard that may hear it.
    fn play(&mut self, sound: Arc<Sound>) {
        let screen = matches!(sound.audience, Audience::Watchers);
        let mut sent = 0;
        for (&listener, peer) in &mut self.peers {
            if listener == sound.from || !peer.connected {
                continue;
            }
            let Some(route) = self.routes.get(&listener) else { continue };
            let hears = match &sound.audience {
                Audience::Channel(channel) => route.may_hear && route.channel == *channel,
                Audience::Whisper(w) => {
                    route.may_hear
                        && (w.sessions.contains(&listener) || w.channels.contains(&route.channel))
                }
                Audience::Watchers => route.hear_screens && route.watching.contains(&sound.from),
            };
            if !hears {
                continue;
            }
            let (slots, mids) = if screen && !peer.screen_slot_mids.is_empty() {
                (&mut peer.screen_slots, &peer.screen_slot_mids)
            } else {
                (&mut peer.slots, &peer.slot_mids)
            };
            let rewritten = slots.rewrite(
                sound.source,
                sound.priority,
                sound.stretch,
                sound.seq,
                sound.timestamp,
                sound.received,
            );
            let Some(out) = rewritten else {
                let missed = if screen {
                    &self.stats.screen_sound_no_slot
                } else {
                    &self.stats.packets_no_slot
                };
                missed.fetch_add(1, Relaxed);
                continue;
            };
            let (mid, opus) = (mids[out.slot], peer.opus);
            let mut api = peer.rtc.direct_api();
            let Some(stream) = api.stream_tx_by_mid(mid, None) else {
                continue;
            };
            stream.write_rtp(
                RtpWrite::new(
                    opus.into(),
                    out.seq.into(),
                    out.timestamp,
                    sound.received,
                    sound.payload.clone(),
                )
                .marker(sound.marker || out.restarted)
                .csrc(&sound.sources),
            );
            sent += 1;
            if !peer.dirty {
                peer.dirty = true;
                self.dirty.push(listener);
            }
        }
        if screen {
            self.stats.screen_bytes_out.fetch_add((sound.payload.len() * sent) as u64, Relaxed);
        } else {
            self.stats.packets_out.fetch_add(sent as u64, Relaxed);
            // Counted once its copies have been sent, at the end of the turn.
            self.forwarded.push(sound);
        }
    }

    /// `sharer` is the session, or with [`CAMERA`] its webcam.
    fn forward_video(&mut self, sharer: SessionId, packet: RtpPacket, received: Instant) {
        let size = packet.payload.len();
        self.stats.screen_bytes_in.fetch_add(size as u64, Relaxed);
        let (owner, camera) = (sharer & !CAMERA, sharer & CAMERA != 0);
        let Some(peer) = self.peers.get_mut(&owner) else { return };
        let limiter = if camera { &mut peer.camera_limiter } else { &mut peer.screen_limiter };
        if size == 0
            || size > MAX_VIDEO_PAYLOAD
            || !limiter.allow((size + PACKET_OVERHEAD) as f64, received)
        {
            self.stats.screen_packets_rejected.fetch_add(1, Relaxed);
            return;
        }
        let shown = |r: &&Arc<Route>| if camera { r.camera } else { r.sharing };
        let Some(from) = self.routes.get(&owner).filter(shown) else { return };
        let payload_type = *packet.header.payload_type;
        let picture = Arc::new(Picture {
            sharer,
            channel: from.channel,
            payload_type,
            seq: *packet.seq_no,
            timestamp: packet.header.timestamp,
            marker: packet.header.marker,
            keyframe_start: starts_keyframe(payload_type, &packet.payload),
            payload: packet.payload,
            received,
        });
        for (i, shard) in self.shards.work.iter().enumerate() {
            if i != self.index {
                let _ = shard.send(Work::Picture(picture.clone()));
            }
        }
        self.show(&picture);
    }

    /// Puts a picture out to the viewers of this shard.
    fn show(&mut self, picture: &Picture) {
        let sharer = picture.sharer;
        let owner = sharer & !CAMERA;
        let size = picture.payload.len();
        let mut waiting = false;
        for (&viewer, peer) in &mut self.peers {
            let Some(route) = self.routes.get(&viewer).filter(|r| {
                viewer != owner && r.watching.contains(&sharer) && r.channel == picture.channel
            }) else {
                continue;
            };
            if !peer.connected {
                continue;
            }
            let Some(view) = peer.view_for(sharer, &route.watching) else { continue };
            let seq = view.rewrite(sharer, picture.seq, picture.keyframe_start);
            waiting |= view.waiting();
            let Some(seq) = seq else { continue };
            let Some(mid) = peer.views.iter().find(|v| v.sharer == Some(sharer)).map(|v| v.mid)
            else {
                continue;
            };
            let mut api = peer.rtc.direct_api();
            let Some(stream) = api.stream_tx_by_mid(mid, None) else { continue };
            stream.write_rtp(
                RtpWrite::new(
                    picture.payload_type.into(),
                    seq.into(),
                    picture.timestamp,
                    picture.received,
                    picture.payload.clone(),
                )
                .marker(picture.marker)
                .nackable(true)
                .csrc(&[sharer]),
            );
            self.stats.screen_bytes_out.fetch_add(size as u64, Relaxed);
            if !peer.dirty {
                peer.dirty = true;
                self.dirty.push(viewer);
            }
        }
        if waiting {
            self.ask_for_keyframe(sharer, picture.received);
        }
    }

    /// Gets a keyframe requested by whichever shard has the sharer, not too often.
    fn ask_for_keyframe(&mut self, sharer: SessionId, now: Instant) {
        if self.peers.contains_key(&(sharer & !CAMERA)) {
            self.request_keyframe(sharer, now);
            return;
        }
        let recently = |at: &Instant| now.saturating_duration_since(*at) < KEYFRAME_ASK_INTERVAL;
        if self.keyframes_asked.get(&sharer).is_some_and(recently) {
            return;
        }
        self.keyframes_asked.insert(sharer, now);
        for (i, shard) in self.shards.work.iter().enumerate() {
            if i != self.index {
                let _ = shard.send(Work::Keyframe(sharer));
            }
        }
    }

    /// Does nothing if one was requested recently, or if the sharer is not in this shard.
    /// Whoever still needs one asks again with the next packet.
    fn request_keyframe(&mut self, sharer: SessionId, now: Instant) {
        let (owner, camera) = (sharer & !CAMERA, sharer & CAMERA != 0);
        let Some(peer) = self.peers.get_mut(&owner) else { return };
        let Some(mid) = (if camera { peer.camera_mid } else { peer.screen_mid }) else { return };
        let recently = |at| now.saturating_duration_since(at) < KEYFRAME_INTERVAL;
        let requested =
            if camera { &mut peer.camera_keyframe_requested } else { &mut peer.keyframe_requested };
        if requested.is_some_and(recently) {
            return;
        }
        *requested = Some(now);
        let mut api = peer.rtc.direct_api();
        // Missing until the first packet has arrived, and that will be a keyframe.
        let Some(stream) = api.stream_rx_by_mid(mid, None) else { return };
        stream.request_keyframe(KeyframeRequestKind::Pli);
        let failed = peer.rtc.handle_input(Input::Timeout(now)).is_err()
            || drive_listener(peer, &mut self.outbox, now).is_err();
        if failed {
            self.lose(owner);
        }
    }

    /// Takes a session out of this shard and the directory.
    fn remove_peer(&mut self, session: SessionId) -> Option<Peer> {
        let peer = self.peers.remove(&session)?;
        let addresses: Vec<_> =
            self.by_address.iter().filter(|(_, s)| **s == session).map(|(a, _)| *a).collect();
        for address in &addresses {
            self.by_address.remove(address);
        }
        self.directory.remove_session(session, peer.ufrag.as_deref(), &addresses);
        Some(peer)
    }

    fn lose(&mut self, session: SessionId) {
        if self.remove_peer(session).is_some() {
            info!(session, "media connection lost");
            let _ = self.events.send(MediaEvent::Lost(session));
        }
    }
}

/// Payload type of retransmitted H.264 packets (RFC 4588).
const H264_REPAIR_PAYLOAD_TYPE: u8 = 103;

fn camera_kbps(screen_kbps: u32) -> u32 {
    screen_kbps.min(MAX_CAMERA_KBPS)
}

fn is_video(payload_type: u8) -> bool {
    payload_type == VP9_PAYLOAD_TYPE || payload_type == H264_PAYLOAD_TYPE
}

/// A packet of voice, from a client or a bot.
struct Voice {
    whisper_id: Option<u32>,
    /// Marked with [`PRIORITY_SPEECH`], which only counts if the route allows it.
    priority: bool,
    stretch: u64,
    seq: u64,
    timestamp: u32,
    marker: bool,
    payload: Arc<[u8]>,
}

struct Lost;

/// While forwarding, voice arriving from the listener is impossible: no datagram
/// of theirs was processed. Anything else is handled as usual.
fn drive_listener(peer: &mut Peer, outbox: &mut Outbox, now: Instant) -> Result<(), Lost> {
    drive_peer(peer, outbox, now).map(|voice| debug_assert!(voice.is_empty()))
}

/// Polls a session until it is idle, putting its datagrams into `outbox`. Returns received
/// packets.
fn drive_peer(peer: &mut Peer, outbox: &mut Outbox, now: Instant) -> Result<Vec<RtpPacket>, Lost> {
    let mut voice = Vec::new();
    loop {
        if !peer.rtc.is_alive() {
            return Err(Lost);
        }
        match peer.rtc.poll_output() {
            Err(e) => {
                debug!("media session failed: {e}");
                return Err(Lost);
            }
            Ok(Output::Timeout(at)) => {
                peer.wake_at = at.max(now + Duration::from_millis(1));
                if !peer.connected {
                    peer.wake_at = peer.wake_at.min(now + CONNECT_TIMEOUT);
                }
                return Ok(voice);
            }
            Ok(Output::Transmit(t)) => outbox.push(t.destination, t.contents.into()),
            Ok(Output::Event(event)) => match event {
                Event::Connected => peer.connected = true,
                Event::IceConnectionStateChange(IceConnectionState::Disconnected) => {
                    return Err(Lost);
                }
                // The first ones, as many as the client said, for the sound of screens.
                Event::MediaAdded(m)
                    if m.kind == MediaKind::Audio
                        && m.direction == Direction::SendOnly
                        && peer.screen_slot_mids.len() < peer.screen_sections =>
                {
                    peer.screen_slot_mids.push(m.mid);
                    peer.screen_slots.add_slot();
                }
                Event::MediaAdded(m)
                    if m.kind == MediaKind::Audio
                        && m.direction == Direction::SendOnly
                        && peer.slot_mids.len() < MAX_SLOTS =>
                {
                    peer.slot_mids.push(m.mid);
                    peer.slots.add_slot();
                }
                // The first that the client sends is its voice, a second the sound of its
                // screen.
                Event::MediaAdded(m)
                    if m.kind == MediaKind::Audio && m.direction == Direction::RecvOnly =>
                {
                    if peer.mic_mid.is_none() {
                        peer.mic_mid = Some(m.mid);
                    } else if peer.sound_mid.is_none() {
                        peer.sound_mid = Some(m.mid);
                    }
                }
                // The first video the client sends is its screen, a second its webcam.
                Event::MediaAdded(m) if m.kind == MediaKind::Video => match m.direction {
                    Direction::RecvOnly if peer.camera_mid.is_none() => {
                        if peer.screen_mid.is_none() {
                            peer.screen_mid = Some(m.mid);
                        } else {
                            peer.camera_mid = Some(m.mid);
                        }
                        // Off by default unless the offer announces a separate stream for
                        // repairs. Clients may just send the same packet again.
                        if let Some(s) = peer.rtc.direct_api().stream_rx_by_mid(m.mid, None) {
                            s.suppress_nack(false);
                        }
                    }
                    Direction::SendOnly if peer.views.len() < MAX_VIEWS => {
                        peer.views.push(ViewSlot {
                            mid: m.mid,
                            view: View::default(),
                            sharer: None,
                        });
                    }
                    _ => {}
                },
                Event::KeyframeRequest(r) => {
                    if let Some(slot) = peer.views.iter_mut().find(|v| v.mid == r.mid) {
                        slot.view.want_keyframe();
                    }
                }
                Event::RtpPacket(packet) => voice.push(packet),
                _ => {}
            },
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const ADVERTISED: &str = "127.0.0.1:9871";

    async fn shard() -> (Shard, mpsc::UnboundedReceiver<MediaEvent>) {
        let (events, lost) = mpsc::unbounded_channel();
        let shard = Shard::new(ShardSetup {
            index: 0,
            socket: Arc::new(UdpSocket::bind("127.0.0.1:0").await.unwrap()),
            advertised: ADVERTISED.parse().unwrap(),
            max_screen_kbps: 0,
            directory: Arc::new(Directory::new(1)),
            shards: Peers { work: vec![mpsc::unbounded_channel().0] },
            waiting: Arc::default(),
            events,
            stats: Arc::default(),
        });
        (shard, lost)
    }

    /// The first request a client sends to find its way to the server.
    fn connection_request(shard: &mut Shard, session: SessionId, from: SocketAddr) -> Vec<u8> {
        let mut rtc = Rtc::builder().set_rtp_mode(true).build(Instant::now());
        rtc.add_local_candidate(Candidate::host(from, "udp").unwrap());
        let mut sdp = rtc.sdp_api();
        sdp.add_media(MediaKind::Audio, Direction::SendOnly, None, None, None);
        let (offer, pending) = sdp.apply().unwrap();
        let offer = Offer { sdp: offer.to_sdp_string(), screen_sound_slots: 0 };
        let answer = shard.connect(session, &offer).unwrap();
        let answer = str0m::change::SdpAnswer::from_sdp_string(&answer).unwrap();
        rtc.sdp_api().accept_answer(pending, answer).unwrap();
        let mut now = Instant::now();
        for _ in 0..100 {
            match rtc.poll_output().unwrap() {
                Output::Transmit(t) => return t.contents.to_vec(),
                Output::Timeout(at) => {
                    now = now.max(at);
                    rtc.handle_input(Input::Timeout(now)).unwrap();
                }
                Output::Event(_) => {}
            }
        }
        panic!("the client sends nothing");
    }

    #[tokio::test]
    async fn repeated_requests_from_elsewhere_do_not_end_a_session() {
        let (mut shard, mut lost) = shard().await;
        let socket = UdpSocket::bind("127.0.0.1:0").await.unwrap();
        let client = socket.local_addr().unwrap();
        let request = connection_request(&mut shard, 1, client);
        shard.handle_datagram(&request, client);
        assert_eq!(shard.by_address.get(&client), Some(&1));

        // Somebody on the way has seen the request and sends it again from many addresses.
        for port in 1..=100 {
            shard.handle_datagram(&request, SocketAddr::new("192.0.2.9".parse().unwrap(), port));
        }
        assert!(lost.try_recv().is_err(), "the session has ended");
        assert!(shard.peers.contains_key(&1));
        assert_eq!(shard.by_address.len(), MAX_ADDRESSES);
        // The client is still answered where it is.
        assert_eq!(shard.by_address.get(&client), Some(&1));
        shard.outbox = Outbox::default();
        shard.handle_datagram(&request, client);
        shard.outbox.send(&shard.socket).await;
        let mut answer = [0; 512];
        let received = socket.recv_from(&mut answer);
        tokio::time::timeout(Duration::from_secs(5), received).await.unwrap().unwrap();
        assert_eq!(answer[..2], [1, 1], "a binding success response");
    }
}
