//! Maps any number of speakers onto a listener's fixed set of audio streams.
//!
//! A client negotiates a handful of receive streams ("slots") once. Whoever
//! talks is given a free slot for the duration, so people joining, leaving or
//! switching channels never require an SDP renegotiation.

use std::time::{Duration, Instant};

use openspeak_protocol::SessionId;

/// What a slot carries: the voice of a session, or the sound of its screen.
pub type SourceId = u64;

pub fn voice_of(session: SessionId) -> SourceId {
    u64::from(session)
}

pub fn screen_sound_of(session: SessionId) -> SourceId {
    1 << 32 | u64::from(session)
}

/// A slot silent for this long may be handed to another speaker.
const STEAL_AFTER: Duration = Duration::from_millis(300);
/// After this much silence the sequence is closed up, so that packets withheld
/// in the meantime (mute, channel change) do not look like network loss.
const REBASE_AFTER: Duration = Duration::from_millis(1000);
const RTP_CLOCK_PER_MS: u128 = 48;
/// Packets missing in a row that still count as loss. Listeners only see the lower 16 bits of a
/// number and guess the rest: after larger gaps they could guess wrong, and would not be able to
/// decrypt anything in this slot any more.
pub const MAX_GAP: u64 = 1000;
/// The time from one number to the next at the quickest pace a speaker may have, 120 a second.
/// Those who leap ahead again and again would otherwise get as far as [`MAX_GAP`] with each
/// packet, and a listener who loses a few dozen in a row could guess wrong after all.
const PACE: Duration = Duration::from_micros(8333);

/// Outgoing RTP numbering for a forwarded packet.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Rewritten {
    pub slot: usize,
    pub seq: u64,
    pub timestamp: u32,
    /// The stream was re-anchored, so this packet starts a new talkspurt.
    pub restarted: bool,
}

/// Tells apart the stretches of a speaker's packets that are for the same people. Listeners
/// who do not hear one of them must not take the gap for network loss.
#[derive(Debug, Default)]
pub struct Stretches {
    whisper: Option<u32>,
    number: u64,
    first_seq: u64,
    last_seq: u64,
}

impl Stretches {
    /// Returns the number of the stretch this packet is in. `None` if it is late and belongs
    /// to one that is already over.
    pub fn enter(&mut self, whisper: Option<u32>, seq: u64) -> Option<u64> {
        if whisper != self.whisper {
            if seq < self.last_seq {
                return None;
            }
            (self.whisper, self.first_seq) = (whisper, seq);
            self.number += 1;
        }
        self.last_seq = self.last_seq.max(seq);
        (seq >= self.first_seq).then_some(self.number)
    }
}

#[derive(Debug, Default)]
struct Slot {
    source: Option<Source>,
    /// Highest sequence number sent, and what went with it.
    last: Option<Last>,
    /// When a speaker at the quickest pace would get to that number. Only counts if later than now.
    due: Option<Instant>,
}

impl Slot {
    /// Packets missing in a row that count as loss now: less if numbers are ahead of their time.
    fn most_missing(&self, now: Instant) -> u64 {
        let ahead = self.due.map_or(Duration::ZERO, |due| due.saturating_duration_since(now));
        MAX_GAP.saturating_sub(ahead.as_micros().div_ceil(PACE.as_micros()) as u64)
    }
}

#[derive(Debug, Clone, Copy)]
struct Source {
    speaker: SourceId,
    /// Whether its last packet was spoken with priority.
    priority: bool,
    stretch: u64,
    seq_offset: i64,
    ts_offset: u32,
    /// Lowest sequence number belonging to this source.
    first_seq: u64,
}

#[derive(Debug, Clone, Copy)]
struct Last {
    seq: u64,
    timestamp: u32,
    at: Instant,
}

#[derive(Debug, Default)]
pub struct SlotMap {
    slots: Vec<Slot>,
}

impl SlotMap {
    pub fn add_slot(&mut self) {
        self.slots.push(Slot::default());
    }

    /// Returns `None` if the packet must be dropped: either every slot is busy
    /// or the packet is older than the point where the stream was re-anchored. Spoken with
    /// `priority`, it takes the slot of somebody without, if all are busy.
    pub fn rewrite(
        &mut self,
        speaker: SourceId,
        priority: bool,
        stretch: u64,
        seq: u64,
        timestamp: u32,
        now: Instant,
    ) -> Option<Rewritten> {
        let index = self.slot_for(speaker, priority, now)?;
        let slot = &mut self.slots[index];

        let idle = slot.last.map(|l| now.saturating_duration_since(l.at));
        let most_missing = slot.most_missing(now);
        let restarted = match slot.source {
            Some(s) => {
                let out = seq as i64 + s.seq_offset;
                (s.speaker, s.stretch) != (speaker, stretch)
                    || idle.is_some_and(|d| d >= REBASE_AFTER)
                    || slot.last.is_some_and(|l| out > (l.seq + most_missing.max(1)) as i64)
            }
            None => true,
        };
        if restarted {
            // Numbering starts low because receivers assume a rollover counter of 0.
            let (first_seq, first_ts) = match slot.last {
                Some(l) => {
                    let elapsed = idle.unwrap_or_default().as_millis() * RTP_CLOCK_PER_MS;
                    (l.seq + 1, l.timestamp.wrapping_add(elapsed as u32))
                }
                None => (1, timestamp),
            };
            // The clock of a speaker runs on while they are not heard here.
            let ts_offset = match slot.source {
                Some(s) if s.speaker == speaker => s.ts_offset,
                _ => first_ts.wrapping_sub(timestamp),
            };
            slot.source = Some(Source {
                speaker,
                priority,
                stretch,
                seq_offset: first_seq as i64 - seq as i64,
                ts_offset,
                first_seq,
            });
        }

        let source = slot.source.as_mut()?;
        source.priority = priority;
        let source = *source;
        let out_seq = u64::try_from(seq as i64 + source.seq_offset).ok()?;
        if out_seq < source.first_seq {
            return None;
        }
        let out_ts = timestamp.wrapping_add(source.ts_offset);
        if slot.last.is_none_or(|l| out_seq > l.seq) {
            let numbers = slot.last.map_or(1, |l| out_seq - l.seq);
            slot.due = Some(slot.due.map_or(now, |due| due.max(now)) + PACE * numbers as u32);
            slot.last = Some(Last { seq: out_seq, timestamp: out_ts, at: now });
        }
        Some(Rewritten { slot: index, seq: out_seq, timestamp: out_ts, restarted })
    }

    fn slot_for(&self, speaker: SourceId, priority: bool, now: Instant) -> Option<usize> {
        let held = |s: &Slot| s.source.is_some_and(|src| src.speaker == speaker);
        if let Some(i) = self.slots.iter().position(held) {
            return Some(i);
        }
        if let Some(i) = self.slots.iter().position(|s| s.last.is_none()) {
            return Some(i);
        }
        // Take the one that has been silent the longest.
        let longest_silent = |candidates: &dyn Fn(&Slot) -> bool| {
            self.slots
                .iter()
                .enumerate()
                .filter(|(_, s)| candidates(s))
                .filter_map(|(i, s)| s.last.map(|l| (i, l.at)))
                .min_by_key(|(_, at)| *at)
        };
        let (i, at) = longest_silent(&|_| true)?;
        if now.saturating_duration_since(at) >= STEAL_AFTER {
            return Some(i);
        }
        // Somebody speaking with priority is heard, even if that cuts off another.
        if priority {
            let without = |s: &Slot| s.source.is_none_or(|src| !src.priority);
            return longest_silent(&without).map(|(i, _)| i);
        }
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const FRAME: Duration = Duration::from_millis(20);

    fn map(slots: usize) -> SlotMap {
        let mut m = SlotMap::default();
        (0..slots).for_each(|_| m.add_slot());
        m
    }

    #[test]
    fn real_loss_stays_visible() {
        let (mut m, t) = (map(1), Instant::now());
        let a = m.rewrite(1, false, 0, 5000, 960, t).unwrap();
        let b = m.rewrite(1, false, 0, 5002, 2880, t + 2 * FRAME).unwrap();
        assert!(a.restarted && !b.restarted);
        assert_eq!(b.seq - a.seq, 2);
        assert_eq!(b.timestamp.wrapping_sub(a.timestamp), 1920);
    }

    #[test]
    fn reordered_packets_keep_their_number() {
        let (mut m, t) = (map(1), Instant::now());
        let a = m.rewrite(1, false, 0, 10, 0, t).unwrap();
        let c = m.rewrite(1, false, 0, 12, 1920, t).unwrap();
        let b = m.rewrite(1, false, 0, 11, 960, t).unwrap();
        assert_eq!([b.seq - a.seq, c.seq - a.seq], [1, 2]);
    }

    #[test]
    fn speakers_use_separate_slots_until_full() {
        let (mut m, t) = (map(2), Instant::now());
        let a = m.rewrite(1, false, 0, 1, 0, t).unwrap();
        let b = m.rewrite(2, false, 0, 1, 0, t).unwrap();
        assert_ne!(a.slot, b.slot);
        assert_eq!(m.rewrite(3, false, 0, 1, 0, t + FRAME), None);
    }

    #[test]
    fn priority_takes_the_slot_silent_longest() {
        let (mut m, t) = (map(2), Instant::now());
        let a = m.rewrite(1, false, 0, 1, 0, t).unwrap();
        let b = m.rewrite(2, false, 0, 1, 0, t + FRAME).unwrap();
        let p = m.rewrite(3, true, 0, 1, 0, t + 2 * FRAME).unwrap();
        assert_eq!(p.slot, a.slot);
        assert!(p.restarted);
        assert_eq!(p.seq, 2, "numbers go on where the other stopped");
        // The one cut off finds no slot until another is silent long enough.
        assert_eq!(m.rewrite(1, false, 0, 2, 960, t + 3 * FRAME), None);
        assert_eq!(m.rewrite(2, false, 0, 2, 960, t + 3 * FRAME).unwrap().slot, b.slot);
    }

    #[test]
    fn priority_does_not_cut_off_priority() {
        let (mut m, t) = (map(1), Instant::now());
        m.rewrite(1, true, 0, 1, 0, t).unwrap();
        assert_eq!(m.rewrite(2, true, 0, 1, 0, t + FRAME), None);
        assert_eq!(m.rewrite(3, false, 0, 1, 0, t + FRAME), None);
        // Once the first speaks as usual again, its slot can be taken.
        m.rewrite(1, false, 0, 2, 960, t + 2 * FRAME).unwrap();
        assert!(m.rewrite(2, true, 0, 1, 0, t + 3 * FRAME).is_some());
    }

    #[test]
    fn idle_slot_is_reused_without_repeating_numbers() {
        let (mut m, t) = (map(1), Instant::now());
        let a = m.rewrite(1, false, 0, 60_000, 5_000_000, t).unwrap();
        let b = m.rewrite(2, false, 0, 7, 123, t + STEAL_AFTER).unwrap();
        assert!(b.restarted);
        assert_eq!(b.seq, a.seq + 1);
        assert_eq!(b.timestamp.wrapping_sub(a.timestamp), 300 * 48);
    }

    #[test]
    fn stale_packet_after_restart_is_dropped() {
        let (mut m, t) = (map(1), Instant::now());
        m.rewrite(1, false, 0, 100, 0, t).unwrap();
        let later = t + REBASE_AFTER;
        assert!(m.rewrite(1, false, 0, 200, 96_000, later).unwrap().restarted);
        // Would collide with a sequence number that is already in use.
        assert_eq!(m.rewrite(1, false, 0, 199, 95_040, later), None);
    }

    #[test]
    fn withheld_packets_do_not_look_like_loss() {
        let (mut m, t) = (map(1), Instant::now());
        let a = m.rewrite(1, false, 0, 100, 0, t).unwrap();
        let b = m.rewrite(1, false, 0, 400, 288_000, t + Duration::from_secs(6)).unwrap();
        assert_eq!(b.seq, a.seq + 1);
    }

    #[test]
    fn listeners_do_not_see_leaps() {
        let (mut m, t) = (map(1), Instant::now());
        let mut last = m.rewrite(1, false, 0, 100, 0, t).unwrap().seq;
        for (i, seq) in [40_000, 80_000, 1 << 40].into_iter().enumerate() {
            let out = m.rewrite(1, false, 0, seq, 960, t + FRAME * i as u32).unwrap();
            assert!(out.restarted);
            assert_eq!(out.seq, last + 1);
            last = out.seq;
        }
        let gap = m.rewrite(1, false, 0, (1 << 40) + MAX_GAP, 1920, t + 4 * FRAME).unwrap();
        assert_eq!((gap.restarted, gap.seq), (false, last + MAX_GAP), "this is loss");
    }

    #[test]
    fn leaping_again_and_again_does_not_get_far() {
        let (mut m, t) = (map(1), Instant::now());
        let first = m.rewrite(1, false, 0, 1, 0, t).unwrap().seq;
        let mut last = first;
        // For three seconds, each packet as far ahead as loss may be.
        for i in 1..=300 {
            let at = t + Duration::from_millis(10) * i;
            let out = m.rewrite(1, false, 0, 1 + u64::from(i) * MAX_GAP, 480 * i, at).unwrap();
            assert!(out.seq > last, "numbers are never used twice");
            last = out.seq;
        }
        assert!(last - first < 2 * MAX_GAP, "{}", last - first);
        // After speaking normally for a while, loss is loss again.
        let mut at = t + Duration::from_secs(3);
        let mut seq = 1 + 300 * MAX_GAP;
        for _ in 0..1000 {
            (at, seq) = (at + FRAME, seq + 1);
            last = m.rewrite(1, false, 0, seq, 0, at).unwrap().seq;
        }
        let out = m.rewrite(1, false, 0, seq + 500, 0, at + 500 * FRAME / 100).unwrap();
        assert_eq!((out.restarted, out.seq), (false, last + 500));
    }

    #[test]
    fn whispering_to_others_does_not_look_like_loss() {
        let (mut m, mut s, t) = (map(1), Stretches::default(), Instant::now());
        let before = s.enter(None, 10).unwrap();
        let a = m.rewrite(1, false, before, 10, 9600, t).unwrap();
        let whisper = s.enter(Some(5), 11).unwrap();
        assert_eq!(s.enter(Some(5), 15), Some(whisper));
        assert_eq!(s.enter(Some(5), 14), Some(whisper), "reordered within the whisper");
        assert_eq!(s.enter(None, 9), None, "too late to tell who may hear it");
        let after = s.enter(None, 16).unwrap();
        assert!(before != whisper && whisper != after);
        let b = m.rewrite(1, false, after, 16, 15360, t + 6 * FRAME).unwrap();
        assert!(b.restarted);
        assert_eq!((b.seq - a.seq, b.timestamp.wrapping_sub(a.timestamp)), (1, 5760));
        assert_eq!(s.enter(Some(5), 15), None);
    }
}
