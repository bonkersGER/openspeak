# Monitoring

The server counts what it does, but never what people say, who they are or where they come
from. There are two ways to look at it.

## In the web interface

The overview shows the load of the last hour: who is connected, voice packets per second, how
long the server needs to pass voice on, the bandwidth for screens and relayed files, lost voice
packets and failed logins. Below that come the processor (the server's share and the whole
machine's), the memory of the server and of the machine, and the traffic of the network adapters.
Inside Docker, the network is that of the server's container; elsewhere, everything the machine
sends and receives, without the loopback, virtual adapters and the bridges of containers. The server keeps a sample every ten seconds in memory, for an hour;
after a restart it starts again. Every account that can log in to the web interface sees it.

## With Prometheus and Grafana

`/metrics` has everything in the text format of Prometheus. Without further settings it only
answers on the server's own machine. To read it from elsewhere, start the server with a token:

```sh
(umask 077 && openssl rand -hex 24 > metrics-token)
openspeak-server --metrics-token-file metrics-token   # or OPENSPEAK_METRICS_TOKEN=<token>
```

A proxy on the same machine that does not send `X-Forwarded-For` looks like that machine itself. So
the token is always needed, also there, with `--trusted-proxy 127.0.0.1` (or `::1`), and with
`--no-tls` without `--trusted-proxy`. If the server cannot know about such a proxy, because neither
is set, set a token yourself, or everybody can read them.

Let Prometheus send the token:

```yaml
scrape_configs:
  - job_name: openspeak
    authorization:
      credentials: <the token>
    static_configs:
      - targets: ["voice.example.org:9870"]
```

From other computers, the server only answers over `https`. Its own certificate is signed by no
authority, so Prometheus has to be given it. Save it on the server's machine, where nobody can be in
between:

```sh
openssl s_client -connect 127.0.0.1:9870 < /dev/null | openssl x509 > openspeak.pem
```

Copy the file to Prometheus and name it there. The certificate is made out to the name `openspeak`,
whatever the address of the server is:

```yaml
    scheme: https
    tls_config:
      ca_file: /etc/prometheus/openspeak.pem
      server_name: openspeak
```

The server renews the certificate after nine years, and a backup from another server brings that
server's one along. Save it again then, or Prometheus reports the server as down. With a certificate
of an authority, `scheme: https` alone is enough. `insecure_skip_verify: true` instead of the two
lines does not check who answers, so anybody between the two can read the token. Use it only if both
run on the same machine.

With Docker, `compose.yaml` brings Prometheus and Grafana along, ready to use:

```sh
# in .env: OPENSPEAK_METRICS_TOKEN=<long random letters and digits>, GRAFANA_PASSWORD=<…>
docker compose --profile monitoring up -d --build
```

Grafana is then at <http://127.0.0.1:3000> on the server's machine, as user `admin`, with the
dashboard "OpenSpeak" on its start page. It shows every metric of the table below. From another computer, reach it through an SSH tunnel
(`ssh -L 3000:127.0.0.1:3000 server`) rather than opening the port. Prometheus keeps 30 days.

Both refuse to start while their setting is missing: Prometheus could not read the server
without the token, and Grafana would let anyone in with its default login admin/admin. Grafana takes the password
only at its first start; change it later in Grafana itself.

Without Docker, the pieces are in [deploy/](../deploy): `prometheus/prometheus.yml` (put the
token into the file it names, and let it check the certificate as above), `prometheus/alerts.yml`,
and `grafana/openspeak.json` to import into any Grafana with a Prometheus data source.

## What is measured

| Metric | Meaning |
|---|---|
| `openspeak_people`, `openspeak_bots`, `openspeak_users` | Connected now; users is both |
| `openspeak_channels`, `openspeak_screens_shared` | Channels, temporary ones included; screens being shared |
| `openspeak_voice_packets_received_total`, `_sent_total` | Voice in, and copies out to listeners |
| `openspeak_voice_packets_rejected_total` | Refused for their size or rate |
| `openspeak_voice_packets_no_slot_total` | Not delivered: the listener had no free stream, too many talked at once |
| `openspeak_screen_sound_packets_no_slot_total` | The same for the sound of shared screens |
| `openspeak_voice_forward_seconds` | Histogram of the time from receiving a voice packet to having sent every copy |
| `openspeak_voice_forward_seconds_max` | The longest of these since the start |
| `openspeak_screen_bytes_received_total`, `_sent_total`, `openspeak_screen_packets_rejected_total` | Shared screens |
| `openspeak_relay_bytes_total` | Encrypted files passed on by the relay |
| `openspeak_failed_logins_total` | Wrong passwords and bot keys |
| `openspeak_kicks_total`, `openspeak_bans_total` | Moderation |
| `openspeak_uptime_seconds`, `openspeak_build_info{version}` | Since when, and which version |
| `openspeak_process_cpu_seconds_total`, `openspeak_process_resident_memory_bytes` | Processor time and memory of the server's process |
| `openspeak_machine_cpu_cores`, `openspeak_machine_cpu_usage_ratio` | Cores of the machine, and the share of them busy between the last two samples (0 to 1) |
| `openspeak_machine_memory_used_bytes`, `_total_bytes` | Memory of the machine |
| `openspeak_network_received_bytes_total`, `_sent_bytes_total` | Network adapters; in Docker, the container's |

## Alerts

[deploy/prometheus/alerts.yml](../deploy/prometheus/alerts.yml) has four examples: the server
cannot be reached, voice is passed on slowly, voice is lost because too many talk at once, and
many logins fail. Adjust the numbers to your server. To be told, Prometheus needs an
Alertmanager; without one, the alerts show up on its "Alerts" page.
