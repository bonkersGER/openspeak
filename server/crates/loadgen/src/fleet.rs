//! All made-up clients together, and the scenarios they play.

use std::sync::Arc;
use std::time::{Duration, Instant};

use anyhow::{Context, Result, bail};
use openspeak_protocol::ChannelId;
use serde::Serialize;
use tokio::sync::{mpsc, oneshot};
use tokio::task::JoinHandle;
use tokio::time::sleep;

use crate::bot::{self, Command, Member, Shared, Talk};
use crate::rng::Rng;
use crate::server::{Metrics, Reading, ServerDelta, Watch};
use crate::tally::{Spread, Tally};

/// How the server is observed, besides through the clients.
pub struct Observer {
    pub metrics_token: Option<String>,
    /// Arguments for `ssh` to reach the server's machine.
    pub ssh: Option<Vec<String>>,
    pub watch: Option<Watch>,
    pub restart_command: Option<String>,
}

struct Group {
    channel: ChannelId,
    members: Vec<usize>,
}

pub struct Fleet {
    shared: Arc<Shared>,
    commands: Vec<mpsc::UnboundedSender<Command>>,
    tasks: Vec<JoinHandle<()>>,
    rng: Rng,
    groups: Vec<Group>,
    observer: Observer,
    pub outcomes: Vec<Outcome>,
}

#[derive(Debug, Serialize)]
pub struct Outcome {
    pub name: String,
    pub clients: usize,
    pub seconds: f64,
    /// From sending to hearing, through the server.
    pub delay: Option<Spread>,
    pub sent: u64,
    pub expected: u64,
    pub received: u64,
    /// Share of `expected` that did not arrive, in percent.
    pub missing_percent: f64,
    /// The same for the sound of screens.
    pub screen_sent: u64,
    pub screen_expected: u64,
    pub screen_received: u64,
    pub screen_missing_percent: f64,
    /// Share of what arrived of the sound of screens that came on streams of its own.
    pub screen_apart_percent: f64,
    /// Voice that came on a stream for the sound of screens.
    pub misplaced: u64,
    pub unsettled: u64,
    pub leaks: u64,
    pub wrong_source: u64,
    pub duplicates: u64,
    pub reordered: u64,
    pub gaps: u64,
    pub foreign: u64,
    pub reconnects: u64,
    pub connect_failures: u64,
    pub connect: Option<Spread>,
    /// How late the 20 ms timer of the speakers fired: how evenly the load generator sent.
    pub timer_late: Option<Spread>,
    pub errors: std::collections::BTreeMap<String, u64>,
    pub examples: Vec<String>,
    pub server: Option<ServerDelta>,
    pub machine: Option<Machine>,
    pub note: Option<String>,
}

#[derive(Debug, Serialize)]
pub struct Machine {
    pub readings: usize,
    pub cpu_percent_mean: f64,
    pub cpu_percent_max: f64,
    pub memory_mib_first: f64,
    pub memory_mib_last: f64,
    /// Increase during the scenario.
    pub udp_receive_errors: u64,
    pub udp_send_errors: u64,
    pub udp_in_errors: u64,
}

impl Machine {
    fn of(readings: &[Reading]) -> Option<Self> {
        let (first, last) = (readings.first()?, readings.last()?);
        let cpu: Vec<_> = readings.iter().map(|r| r.cpu_percent).collect();
        Some(Self {
            readings: readings.len(),
            cpu_percent_mean: cpu.iter().sum::<f64>() / cpu.len() as f64,
            cpu_percent_max: cpu.iter().copied().fold(0.0, f64::max),
            memory_mib_first: first.memory_mib,
            memory_mib_last: last.memory_mib,
            udp_receive_errors: last.udp_receive_errors.saturating_sub(first.udp_receive_errors),
            udp_send_errors: last.udp_send_errors.saturating_sub(first.udp_send_errors),
            udp_in_errors: last.udp_in_errors.saturating_sub(first.udp_in_errors),
        })
    }
}

/// Changing groups often, like after a round of a game.
const SHUFFLE_EVERY: Duration = Duration::from_secs(5);
const ROUND_EVERY: Duration = Duration::from_secs(60);
/// The server admits 30 logins from one address at once, then one every 2 s (`LOGIN_RATE`).
/// All made-up clients come from one address.
const LOGIN_BURST: usize = 28;
const LOGIN_EVERY: Duration = Duration::from_millis(2100);
/// How long it takes until all are back after everybody lost the connection.
fn readmission(clients: usize) -> Duration {
    Duration::from_secs(60) + LOGIN_EVERY * clients.saturating_sub(LOGIN_BURST) as u32
}
/// Before measuring, so that everybody is where they should be.
const WARM_UP: Duration = Duration::from_secs(3);

impl Fleet {
    pub async fn start(shared: Arc<Shared>, clients: usize, observer: Observer) -> Result<Self> {
        *shared.roster.lock().expect("not poisoned") = vec![Member::default(); clients];
        let mut fleet = Self {
            rng: Rng::new(shared.seed),
            shared,
            commands: Vec::new(),
            tasks: Vec::new(),
            groups: Vec::new(),
            observer,
            outcomes: Vec::new(),
        };
        let began = Instant::now();
        for index in 0..clients {
            let (tx, rx) = mpsc::unbounded_channel();
            fleet.tasks.push(tokio::spawn(bot::run(index, fleet.shared.clone(), rx)));
            fleet.commands.push(tx);
            // Not all at the same moment, like people arriving, and no faster than the server
            // admits them from one address.
            // The server does not limit its own machine.
            let limited = !fleet.shared.target.address.ip().is_loopback();
            let paced = limited && index + 1 >= LOGIN_BURST;
            sleep(if paced { LOGIN_EVERY } else { Duration::from_millis(20) }).await;
        }
        if let Err(e) = fleet.wait_for_all(Duration::from_secs(60)).await {
            let tally = fleet.shared.tally();
            eprintln!("Fehler vom Server: {:?}", tally.errors);
            for example in &tally.examples {
                eprintln!("  {example}");
            }
            return Err(e.context("logging in"));
        }
        let tally = std::mem::take(&mut *fleet.shared.tally());
        let mut outcome = fleet.outcome("Anmeldung", began.elapsed(), tally, None, None);
        outcome.note = Some(format!("{clients} Clients in {:.1} s", began.elapsed().as_secs_f64()));
        fleet.print(&outcome);
        fleet.outcomes.push(outcome);
        Ok(fleet)
    }

    fn clients(&self) -> usize {
        self.commands.len()
    }

    fn send(&self, index: usize, command: Command) {
        let _ = self.commands[index].send(command);
    }

    fn talk(&self, indices: impl IntoIterator<Item = usize>, talk: Talk) {
        for i in indices {
            self.send(i, Talk::into_command(talk));
        }
    }

    fn all_silent(&self) {
        self.talk(0..self.clients(), Talk::Silent);
    }

    /// Waits until every client has its media connection.
    async fn wait_for_all(&self, limit: Duration) -> Result<()> {
        let until = Instant::now() + limit;
        loop {
            let ready =
                self.shared.roster.lock().expect("not poisoned").iter().filter(|m| m.media).count();
            if ready == self.clients() {
                return Ok(());
            }
            if Instant::now() > until {
                bail!("only {ready} of {} clients connected", self.clients());
            }
            sleep(Duration::from_millis(100)).await;
        }
    }

    /// Waits until every member of every group is in its channel.
    async fn wait_for_groups(&self) -> Result<()> {
        let until = Instant::now() + Duration::from_secs(20);
        loop {
            let misplaced = {
                let roster = self.shared.roster.lock().expect("not poisoned");
                self.groups
                    .iter()
                    .flat_map(|g| g.members.iter().map(move |&m| (g.channel, m)))
                    .filter(|&(channel, m)| roster[m].channel != Some(channel))
                    .count()
            };
            if misplaced == 0 {
                return Ok(());
            }
            if Instant::now() > until {
                bail!("{misplaced} clients did not get to their group");
            }
            sleep(Duration::from_millis(100)).await;
        }
    }

    /// Puts all clients into groups of these sizes, each in a new temporary channel. Sizes must
    /// add up to the number of clients.
    async fn arrange(&mut self, sizes: &[usize]) -> Result<()> {
        assert_eq!(sizes.iter().sum::<usize>(), self.clients());
        // Some may still be away or connecting again after what was measured before.
        self.wait_for_all(Duration::from_secs(60)).await?;
        let mut order: Vec<usize> = (0..self.clients()).collect();
        self.rng.shuffle(&mut order);
        let mut groups = Vec::new();
        let mut rest = order.as_slice();
        for (number, &size) in sizes.iter().enumerate() {
            let (members, more) = rest.split_at(size);
            rest = more;
            let (reply, answer) = oneshot::channel();
            let name = format!("lg-{:08x}-{}", self.shared.run, number + 1);
            // A new name each time: channels of an earlier arrangement may still exist.
            let name = format!("{name}-{}", self.rng.below(1_000_000));
            self.send(members[0], Command::Create { name, reply });
            let channel = answer
                .await
                .context("client gone")?
                .map_err(|e| anyhow::anyhow!("creating a channel was refused: {e}"))?;
            groups.push(Group { channel, members: members.to_vec() });
        }
        for group in &groups {
            for &m in &group.members[1..] {
                self.send(m, Command::Join(group.channel));
            }
        }
        self.groups = groups;
        self.wait_for_groups().await
    }

    /// One big group of a fifth and groups of about ten for the rest, as at a LAN party.
    fn party_sizes(&self) -> Vec<usize> {
        let n = self.clients();
        let big = (n / 5).max(2).min(n);
        let rest = n - big;
        let count = (rest / 10).max(usize::from(rest > 0));
        let mut sizes = vec![big];
        for i in 0..count {
            sizes.push(rest / count + usize::from(i < rest % count));
        }
        sizes
    }

    /// Lets the big group talk with up to 8 and the others with up to 3.
    fn party_talk(&self) {
        self.all_silent();
        for (number, group) in self.groups.iter().enumerate() {
            let talkers = if number == 0 { 8 } else { 3 };
            self.talk(group.members.iter().copied().take(talkers), Talk::Human);
        }
    }

    /// Runs for `length` while `during` acts every second, then records what was counted.
    async fn measure(
        &mut self,
        name: &str,
        length: Duration,
        mut during: impl FnMut(&mut Self, Duration),
    ) -> Result<()> {
        sleep(WARM_UP).await;
        let before = self.metrics().await;
        if let Some(watch) = &self.observer.watch {
            watch.take();
        }
        drop(std::mem::take(&mut *self.shared.tally()));
        let began = Instant::now();
        while began.elapsed() < length {
            sleep(Duration::from_secs(1).min(length - began.elapsed())).await;
            during(self, began.elapsed());
        }
        let tally = std::mem::take(&mut *self.shared.tally());
        let after = self.metrics().await;
        let server = before.zip(after).map(|(b, a)| a.since(&b));
        let machine = self.observer.watch.as_ref().and_then(|w| Machine::of(&w.take()));
        let outcome = self.outcome(name, began.elapsed(), tally, server, machine);
        self.print(&outcome);
        let unread = self.observer.watch.is_some() && outcome.machine.is_none();
        self.outcomes.push(outcome);
        if unread {
            self.note("Keine Messwerte vom Rechner des Servers, SSH und Container prüfen".into());
        }
        Ok(())
    }

    async fn metrics(&self) -> Option<Metrics> {
        let token = self.observer.metrics_token.as_deref();
        match Metrics::fetch(&self.shared.target, token).await {
            Ok(m) => Some(m),
            Err(e) => {
                eprintln!("  /metrics nicht lesbar: {e:#}");
                None
            }
        }
    }

    fn outcome(
        &self,
        name: &str,
        length: Duration,
        t: Tally,
        server: Option<ServerDelta>,
        machine: Option<Machine>,
    ) -> Outcome {
        let missing = t.expected.saturating_sub(t.received);
        let percent =
            |part: u64, of: u64| if of == 0 { 0.0 } else { 100.0 * part as f64 / of as f64 };
        Outcome {
            screen_sent: t.screen_sent,
            screen_expected: t.screen_expected,
            screen_received: t.screen_received,
            screen_missing_percent: percent(
                t.screen_expected.saturating_sub(t.screen_received),
                t.screen_expected,
            ),
            screen_apart_percent: percent(t.screen_apart, t.screen_received),
            misplaced: t.misplaced,
            name: name.into(),
            clients: self.clients(),
            seconds: length.as_secs_f64(),
            delay: t.delay.summary(),
            sent: t.sent,
            expected: t.expected,
            received: t.received,
            missing_percent: if t.expected == 0 {
                0.0
            } else {
                100.0 * missing as f64 / t.expected as f64
            },
            unsettled: t.unsettled,
            leaks: t.leaks,
            wrong_source: t.wrong_source,
            duplicates: t.duplicates,
            reordered: t.reordered,
            gaps: t.gaps,
            foreign: t.foreign,
            reconnects: t.reconnects,
            connect_failures: t.connect_failures,
            connect: t.connect.summary(),
            timer_late: t.timer_late.summary(),
            errors: t.errors,
            examples: t.examples,
            server,
            machine,
            note: None,
        }
    }

    fn print(&self, o: &Outcome) {
        println!("\n== {} ({} Clients, {:.0} s)", o.name, o.clients, o.seconds);
        if let Some(d) = o.delay {
            println!(
                "  Verzögerung   Median {:.1} ms, p95 {:.1} ms, p99 {:.1} ms, max {:.1} ms ({} Pakete)",
                d.median_ms, d.p95_ms, d.p99_ms, d.max_ms, d.count
            );
        }
        if o.expected > 0 {
            println!(
                "  Zustellung    {} gesendet, {} von {} erwarteten Kopien erhalten, {:.2} % fehlen",
                o.sent, o.received, o.expected, o.missing_percent
            );
        }
        if o.screen_expected > 0 {
            println!(
                "  Bildschirm    {} gesendet, {} von {} erwarteten Kopien erhalten, {:.2} % fehlen, {:.0} % auf eigenen Plätzen",
                o.screen_sent,
                o.screen_received,
                o.screen_expected,
                o.screen_missing_percent,
                o.screen_apart_percent
            );
        }
        let faults = [
            ("Stimme auf Bildschirm-Platz", o.misplaced),
            ("falsche Gruppe", o.leaks),
            ("falscher Absender", o.wrong_source),
            ("doppelt", o.duplicates),
            ("vertauscht", o.reordered),
            ("Lücken", o.gaps),
            ("fremde Pakete", o.foreign),
            ("Wiederverbindungen", o.reconnects),
            ("fehlgeschlagene Anmeldungen", o.connect_failures),
        ];
        let faults: Vec<_> =
            faults.iter().filter(|(_, n)| *n > 0).map(|(what, n)| format!("{what} {n}")).collect();
        println!(
            "  Auffällig     {}",
            if faults.is_empty() { "nichts".into() } else { faults.join(", ") }
        );
        if !o.errors.is_empty() {
            println!("  Server-Fehler {:?}", o.errors);
        }
        if let Some(s) = &o.server {
            let ms = |v: Option<f64>| v.map_or("-".into(), |v| format!("≤ {v} ms"));
            println!(
                "  Server        {} rein, {} raus, {} ohne Slot, {} Bildschirm-Ton ohne Platz, {} abgewiesen; Weiterleitung p50 {}, p99 {}",
                s.packets_in,
                s.packets_out,
                s.no_slot,
                s.screen_no_slot,
                s.rejected,
                ms(s.forward_p50_ms_at_most),
                ms(s.forward_p99_ms_at_most)
            );
        }
        if let Some(m) = &o.machine {
            println!(
                "  Rechner       CPU Mittel {:.1} %, Spitze {:.1} %; RAM {:.0} → {:.0} MiB; UDP-Fehler {} / {} / {}",
                m.cpu_percent_mean,
                m.cpu_percent_max,
                m.memory_mib_first,
                m.memory_mib_last,
                m.udp_receive_errors,
                m.udp_send_errors,
                m.udp_in_errors
            );
        }
        if let Some(t) = o.timer_late
            && t.p99_ms > 5.0
        {
            println!("  Generator     Takt p99 {:.1} ms zu spät (sendet ungleichmäßig)", t.p99_ms);
        }
        if let Some(c) = o.connect {
            println!("  Anmeldung     Median {:.0} ms, max {:.0} ms", c.median_ms, c.max_ms);
        }
        if let Some(note) = &o.note {
            println!("  Hinweis       {note}");
        }
        for e in o.examples.iter().take(5) {
            println!("  Beispiel      {e}");
        }
    }

    // ----- Scenarios -----

    pub async fn idle(&mut self, length: Duration) -> Result<()> {
        self.all_silent();
        self.groups.clear();
        self.measure("A Leerlauf", length, |_, _| {}).await
    }

    pub async fn party(&mut self, length: Duration) -> Result<()> {
        let sizes = self.party_sizes();
        self.arrange(&sizes).await?;
        self.party_talk();
        self.measure("B LAN-Party", length, |_, _| {}).await?;
        self.note(format!("Gruppen {sizes:?}"));
        Ok(())
    }

    pub async fn moving(&mut self, length: Duration) -> Result<()> {
        if self.groups.len() < 2 {
            let sizes = self.party_sizes();
            self.arrange(&sizes).await?;
        }
        self.party_talk();
        let mut next_shuffle = SHUFFLE_EVERY;
        let mut next_round = ROUND_EVERY;
        self.measure("C Gruppenwechsel", length, |fleet, elapsed| {
            if elapsed >= next_shuffle {
                next_shuffle += SHUFFLE_EVERY;
                fleet.move_some(1);
            }
            if elapsed >= next_round {
                next_round += ROUND_EVERY;
                fleet.move_some(10);
            }
        })
        .await
    }

    /// Moves `count` clients to other groups, never emptying one.
    fn move_some(&mut self, count: usize) {
        if self.groups.len() < 2 {
            return;
        }
        for _ in 0..count {
            let from = self.rng.below(self.groups.len() as u64) as usize;
            if self.groups[from].members.len() <= 2 {
                continue;
            }
            let mut to = self.rng.below(self.groups.len() as u64 - 1) as usize;
            if to >= from {
                to += 1;
            }
            let at = self.rng.below(self.groups[from].members.len() as u64) as usize;
            let member = self.groups[from].members.remove(at);
            self.groups[to].members.push(member);
            let channel = self.groups[to].channel;
            self.send(member, Command::Join(channel));
        }
    }

    pub async fn full_slots(&mut self, length: Duration) -> Result<()> {
        let n = self.clients().min(20);
        let mut sizes = vec![n];
        if self.clients() > n {
            sizes.push(self.clients() - n);
        }
        self.arrange(&sizes).await?;
        let big: Vec<_> = self.groups[0].members.clone();
        self.all_silent();
        self.talk(big.iter().copied().take(2), Talk::Always);
        self.talk(big.iter().copied().skip(2).take(10), Talk::Human);
        self.measure("D1 Offene Mikrofone (2 dauernd, 10 normal)", length, |_, _| {}).await?;
        self.note("Fehlende Kopien sind hier erwartet, wenn mehr Personen gleichzeitig reden, als der Server Plätze für Stimmen hat".into());
        self.all_silent();
        self.talk(big.iter().copied().take(12), Talk::Always);
        self.measure("D2 12 reden gleichzeitig", length, |_, _| {}).await?;
        let slots = self.shared.slots;
        if slots < 12 {
            let missing = 100 * (12 - slots) / 12;
            self.note(format!(
                "Erwartet: jeder Hörer bekommt {slots} von 12, also fehlen gut {missing} %"
            ));
        } else {
            self.note(format!("Erwartet: mit {slots} Slots hört jeder alle 12"));
        }
        Ok(())
    }

    pub async fn announcement(&mut self, length: Duration) -> Result<()> {
        let n = self.clients();
        self.arrange(&[n]).await?;
        let all: Vec<_> = self.groups[0].members.clone();
        self.all_silent();
        self.talk(all.iter().copied().take(1), Talk::Always);
        self.measure("E1 Ansage an alle, 1 Sprecher", length, |_, _| {}).await?;
        self.talk(all.iter().copied().take(8), Talk::Always);
        self.measure("E2 Alle in einem Channel, 8 Sprecher", length, |_, _| {}).await?;
        // The worst case of more slots: as many talking as each may hear.
        let slots = self.shared.slots;
        if slots > 8 {
            self.talk(all.iter().copied().take(slots), Talk::Always);
            let title = format!("E3 Alle in einem Channel, {slots} Sprecher");
            self.measure(&title, length, |_, _| {}).await?;
        }
        Ok(())
    }

    /// Some share their screen with sound and everybody watches, while 12 talk at once.
    pub async fn screen_sound(&mut self, length: Duration) -> Result<()> {
        let n = self.clients().min(20);
        let mut sizes = vec![n];
        if self.clients() > n {
            sizes.push(self.clients() - n);
        }
        self.arrange(&sizes).await?;
        let group = self.groups[0].members.clone();
        self.screens(&group, 2, "I1 20er-Gruppe: 2 Bildschirme mit Ton, 12 reden", length).await?;
        if self.clients() > n {
            let n = self.clients();
            self.arrange(&[n]).await?;
            let all = self.groups[0].members.clone();
            let title = format!("I2 alle {n} in einem: 4 Bildschirme mit Ton, 12 reden");
            self.screens(&all, 4, &title, length).await?;
        }
        Ok(())
    }

    async fn screens(
        &mut self,
        members: &[usize],
        sharers: usize,
        title: &str,
        length: Duration,
    ) -> Result<()> {
        let (sharing, rest) = members.split_at(sharers.min(members.len()));
        self.all_silent();
        for &i in sharing {
            self.send(i, Command::Share(true));
        }
        // Watching needs the sharing to be known.
        sleep(Duration::from_secs(2)).await;
        for &i in members {
            self.send(i, Command::Watch(true));
        }
        self.talk(rest.iter().copied().take(12), Talk::Always);
        self.measure(title, length, |_, _| {}).await?;
        let slots = self.shared.slots;
        self.note(if self.shared.screen_sound_apart {
            format!("Erwartet: mit {slots} Slots fehlt keine Stimme und kein Bildschirm-Ton")
        } else {
            format!("Wie ältere Clients: Bildschirm-Ton und 12 Stimmen teilen sich {slots} Slots")
        });
        self.all_silent();
        for &i in members {
            self.send(i, Command::Watch(false));
        }
        for &i in sharing {
            self.send(i, Command::Share(false));
        }
        Ok(())
    }

    pub async fn coming_and_going(&mut self, length: Duration) -> Result<()> {
        let sizes = self.party_sizes();
        self.arrange(&sizes).await?;
        self.party_talk();
        // A tenth per minute, one at a time.
        let every = Duration::from_secs(60) / (self.clients() as u32 / 10).max(1);
        let mut next = every;
        self.measure("F Kommen und Gehen", length, |fleet, elapsed| {
            if elapsed >= next {
                next += every;
                let who = fleet.rng.below(fleet.clients() as u64) as usize;
                let away = Duration::from_secs(1 + fleet.rng.below(30));
                fleet.send(who, Command::Away(away));
            }
        })
        .await
    }

    pub async fn restart(&mut self, length: Duration) -> Result<()> {
        let (Some(ssh), Some(command)) =
            (self.observer.ssh.clone(), self.observer.restart_command.clone())
        else {
            bail!("G braucht --ssh und --allow-restart");
        };
        let sizes = self.party_sizes();
        self.arrange(&sizes).await?;
        self.party_talk();
        println!("\n.. Server wird neu gestartet");
        let began = Instant::now();
        crate::server::remote(&ssh, &command).await?;
        // Everybody loses the connection, then comes back by themselves.
        sleep(Duration::from_secs(2)).await;
        self.wait_for_all(readmission(self.clients())).await?;
        let back = began.elapsed();
        // Temporary channels are gone with the restart.
        self.arrange(&sizes).await?;
        self.party_talk();
        self.measure("G Nach Server-Neustart", length, |_, _| {}).await?;
        self.note(format!(
            "Alle {} Clients nach {:.1} s wieder da",
            self.clients(),
            back.as_secs_f64()
        ));
        Ok(())
    }

    pub async fn endurance(&mut self, length: Duration) -> Result<()> {
        let sizes = self.party_sizes();
        self.arrange(&sizes).await?;
        self.party_talk();
        let away_every = Duration::from_secs(60) / (self.clients() as u32 / 10).max(1);
        let (mut next_shuffle, mut next_round, mut next_away) =
            (SHUFFLE_EVERY, ROUND_EVERY, away_every);
        self.measure("H Dauerlauf", length, |fleet, elapsed| {
            if elapsed >= next_shuffle {
                next_shuffle += SHUFFLE_EVERY;
                fleet.move_some(1);
            }
            if elapsed >= next_round {
                next_round += ROUND_EVERY;
                fleet.move_some(10);
            }
            if elapsed >= next_away {
                next_away += away_every;
                let who = fleet.rng.below(fleet.clients() as u64) as usize;
                let away = Duration::from_secs(1 + fleet.rng.below(30));
                fleet.send(who, Command::Away(away));
            }
        })
        .await
    }

    fn note(&mut self, text: String) {
        if let Some(last) = self.outcomes.last_mut() {
            last.note = Some(match last.note.take() {
                Some(before) => format!("{before}; {text}"),
                None => text,
            });
            println!("  Hinweis       {}", last.note.as_deref().unwrap_or_default());
        }
    }

    pub async fn finish(self) {
        for tx in &self.commands {
            let _ = tx.send(Command::Quit);
        }
        for task in self.tasks {
            let _ = tokio::time::timeout(Duration::from_secs(5), task).await;
        }
    }
}

impl Talk {
    fn into_command(self) -> Command {
        Command::Talk(self)
    }
}

#[cfg(test)]
mod tests {
    use std::sync::Mutex;

    use super::*;
    use crate::net::Target;

    async fn fleet(clients: usize, slots: usize) -> Fleet {
        let address = crate::local::start(clients).unwrap();
        let shared = Arc::new(Shared {
            target: Target::plain(address),
            password: None,
            slots,
            screen_sound_apart: true,
            run: 7,
            seed: 3,
            start: Instant::now(),
            tally: Mutex::default(),
            roster: Mutex::default(),
        });
        let metrics_token = Some(crate::local::METRICS_TOKEN.to_owned());
        let observer = Observer { metrics_token, ssh: None, watch: None, restart_command: None };
        Fleet::start(shared, clients, observer).await.unwrap()
    }

    /// Two groups, people moving between them: everybody hears exactly their own group.
    #[tokio::test(flavor = "multi_thread")]
    async fn groups_hear_only_themselves_while_people_move() {
        let mut fleet = fleet(8, 8).await;
        fleet.arrange(&[4, 4]).await.unwrap();
        fleet.talk([fleet.groups[0].members[0], fleet.groups[1].members[0]], Talk::Always);
        fleet.measure("moving", Duration::from_secs(3), |f, _| f.move_some(1)).await.unwrap();
        let o = fleet.outcomes.last().unwrap();
        assert!(o.received > 100, "{o:?}");
        assert_eq!((o.leaks, o.wrong_source, o.duplicates, o.foreign), (0, 0, 0, 0), "{o:?}");
        assert!(o.missing_percent < 1.0, "{o:?}");
        let server = o.server.as_ref().unwrap();
        assert_eq!((server.no_slot, server.rejected), (0, 0), "{o:?}");
        fleet.finish().await;
    }

    /// With two slots and three others talking, each listener hears two of them.
    #[tokio::test(flavor = "multi_thread")]
    async fn missing_slots_are_counted() {
        let mut fleet = fleet(4, 2).await;
        fleet.arrange(&[4]).await.unwrap();
        fleet.talk(0..4, Talk::Always);
        fleet.measure("slots", Duration::from_secs(2), |_, _| {}).await.unwrap();
        let o = fleet.outcomes.last().unwrap();
        assert_eq!((o.leaks, o.wrong_source), (0, 0), "{o:?}");
        assert!((28.0..40.0).contains(&o.missing_percent), "a third missing: {o:?}");
        assert!(o.server.as_ref().unwrap().no_slot > 0, "{o:?}");
        fleet.finish().await;
    }
}
