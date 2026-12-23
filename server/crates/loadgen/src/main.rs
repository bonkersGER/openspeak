//! Many made-up OpenSpeak clients at once, to see how a server copes. See docs/loadgen-plan.md.
//!
//!   openspeak-loadgen --local --clients 20 --seconds 20
//!   openspeak-loadgen --server 10.10.80.224:9870 --key <fingerprint> --clients 100 \
//!                     --metrics-token … --ssh "-i ~/.ssh/key root@10.10.80.224" --out run.json

mod bot;
mod fleet;
mod local;
mod net;
mod packet;
mod rng;
mod server;
mod tally;

use std::net::SocketAddr;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use anyhow::{Context, Result, bail};
use clap::Parser;

use crate::bot::Shared;
use crate::fleet::{Fleet, Observer};
use crate::net::Target;
use crate::server::Watch;

#[derive(Parser)]
#[command(about = "Many made-up OpenSpeak clients at once, to measure a server under load")]
struct Args {
    /// Address of the server, like 10.10.80.224:9870.
    #[arg(long, required_unless_present = "local")]
    server: Option<SocketAddr>,
    /// Fingerprint of the server's key, as in its openspeak:// link after the #.
    #[arg(long, required_unless_present_any = ["local", "no_tls"])]
    key: Option<String>,
    /// For a server without TLS.
    #[arg(long)]
    no_tls: bool,
    /// Starts a server in this process instead, to try the load generator itself.
    #[arg(long, conflicts_with = "server")]
    local: bool,
    /// The server's password, if it has one.
    #[arg(long, env = "OPENSPEAK_PASSWORD", hide_env_values = true)]
    password: Option<String>,
    #[arg(long, default_value_t = 100)]
    clients: usize,
    /// Receive streams per client, as the real client negotiates.
    #[arg(long, default_value_t = 12)]
    slots: usize,
    /// Hear the sound of screens among the voices, as clients before 0.1.20 did, even if the
    /// server offers streams of its own for it.
    #[arg(long)]
    screen_sound_among_voices: bool,
    /// Which scenarios, comma separated: a to i, or all (a to f; g, h and i only when named).
    #[arg(long, default_value = "all")]
    scenario: String,
    /// Length of each scenario but h.
    #[arg(long, default_value = "5m", value_parser = parse_duration)]
    seconds: Duration,
    /// Length of scenario h.
    #[arg(long, default_value = "8h", value_parser = parse_duration)]
    duration: Duration,
    #[arg(long, env = "OPENSPEAK_METRICS_TOKEN", hide_env_values = true)]
    metrics_token: Option<String>,
    /// Reaches the server's machine to watch CPU, memory and UDP errors: the arguments for ssh,
    /// like "-i ~/.ssh/key root@host".
    #[arg(long, allow_hyphen_values = true)]
    ssh: Option<String>,
    /// The server's Docker container there.
    #[arg(long, default_value = "openspeak-server-1")]
    container: String,
    /// Lets scenario g restart the server.
    #[arg(long, requires = "ssh")]
    allow_restart: bool,
    #[arg(long, default_value = "cd /opt/openspeak && docker compose restart server")]
    restart_command: String,
    /// Start of the random numbers, so that runs can be repeated.
    #[arg(long, default_value_t = 1)]
    seed: u64,
    /// Writes all results there as JSON.
    #[arg(long)]
    out: Option<std::path::PathBuf>,
}

/// `90s`, `5m`, `8h` or plain seconds.
fn parse_duration(text: &str) -> Result<Duration, String> {
    let (number, unit) =
        text.split_at(text.find(|c: char| !c.is_ascii_digit()).unwrap_or(text.len()));
    let n: u64 = number.parse().map_err(|_| format!("not a duration: {text}"))?;
    let seconds = match unit {
        "" | "s" => n,
        "m" => n * 60,
        "h" => n * 3600,
        _ => return Err(format!("unknown unit in {text}; use s, m or h")),
    };
    Ok(Duration::from_secs(seconds))
}

fn main() -> Result<()> {
    let args = Args::parse();
    if args.clients < 2 {
        bail!("at least 2 clients");
    }
    let target = if args.local {
        Target::plain(local::start(args.clients)?)
    } else {
        let address = args.server.expect("required by clap");
        match &args.key {
            Some(key) if !args.no_tls => Target::pinned(address, key),
            _ => Target::plain(address),
        }
    };
    let runtime = tokio::runtime::Builder::new_multi_thread().enable_all().build()?;
    runtime.block_on(run(args, target))
}

async fn run(args: Args, target: Target) -> Result<()> {
    let wanted: Vec<_> = args.scenario.split(',').map(|s| s.trim().to_ascii_lowercase()).collect();
    let all = wanted.iter().any(|s| s == "all");
    let has = |s: &str| wanted.iter().any(|w| w == s) || (all && "abcdef".contains(s));
    if has("g") && !args.allow_restart {
        bail!("scenario g restarts the server: add --allow-restart");
    }

    let run = SystemTime::now().duration_since(UNIX_EPOCH)?.subsec_nanos() ^ 0x5a5a_5a5a;
    let shared = Arc::new(Shared {
        target,
        password: args.password.clone(),
        slots: args.slots,
        screen_sound_apart: !args.screen_sound_among_voices,
        run,
        seed: args.seed,
        start: Instant::now(),
        tally: Mutex::default(),
        roster: Mutex::default(),
    });
    let ssh: Option<Vec<String>> =
        args.ssh.as_ref().map(|s| s.split_whitespace().map(expand_home).collect());
    let watch = match &ssh {
        Some(ssh) => Some(Watch::start(ssh, &args.container).context("watching over SSH")?),
        None => None,
    };
    let observer = Observer {
        metrics_token: match args.local {
            true => Some(local::METRICS_TOKEN.to_owned()),
            false => args.metrics_token.clone(),
        },
        restart_command: args.allow_restart.then(|| args.restart_command.clone()),
        ssh,
        watch,
    };
    println!(
        "Lauf {run:08x}: {} Clients gegen {}, je Szenario {} s",
        args.clients,
        shared.target.address,
        args.seconds.as_secs()
    );

    let address = shared.target.address.to_string();
    let mut fleet = Fleet::start(shared, args.clients, observer).await?;
    let length = args.seconds;
    let result: Result<()> = async {
        if has("a") {
            fleet.idle(length).await?;
        }
        if has("b") {
            fleet.party(length).await?;
        }
        if has("c") {
            fleet.moving(length).await?;
        }
        if has("d") {
            fleet.full_slots(length).await?;
        }
        if has("e") {
            fleet.announcement(length).await?;
        }
        if has("f") {
            fleet.coming_and_going(length).await?;
        }
        if has("i") {
            fleet.screen_sound(length).await?;
        }
        if has("g") {
            fleet.restart(length).await?;
        }
        if has("h") {
            fleet.endurance(args.duration).await?;
        }
        Ok(())
    }
    .await;
    if let Err(e) = &result {
        eprintln!("\nAbgebrochen: {e:#}");
    }
    if let Some(path) = &args.out {
        let json = serde_json::json!({
            "run": format!("{run:08x}"),
            "server": address,
            "clients": args.clients,
            "slots": args.slots,
            "screen_sound_apart": !args.screen_sound_among_voices,
            "seed": args.seed,
            "outcomes": fleet.outcomes,
        });
        std::fs::write(path, serde_json::to_string_pretty(&json)?)?;
        println!("\nErgebnisse in {}", path.display());
    }
    fleet.finish().await;
    result
}

/// ssh on Windows does not expand `~` in arguments it is given.
fn expand_home(arg: &str) -> String {
    match (arg.strip_prefix("~/"), std::env::var("USERPROFILE").or_else(|_| std::env::var("HOME")))
    {
        (Some(rest), Ok(home)) => format!("{home}/{rest}"),
        _ => arg.to_owned(),
    }
}
