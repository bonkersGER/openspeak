// The server's load during the last hour, on the overview. The server takes a sample every
// ten seconds and keeps an hour of them; nothing is stored.

import { type PointerEvent, useId, useState } from "react";
import { type Stats, type StatsSample, useData } from "../api";
import { type Text, t } from "../i18n";
import { locale } from "../language";

const WIDTH = 600;
const HEIGHT = 120;
const times = new Intl.DateTimeFormat(locale, { hour: "2-digit", minute: "2-digit", second: "2-digit" });
const number = (value: number, digits = 1) =>
  value.toLocaleString(locale, { maximumFractionDigits: digits });

/// Keeps the tooltip on the side of the crosshair where there is room.
const tooltipPlace = (percent: number) =>
  percent > 50 ? { right: `${100 - percent}%` } : { left: `${percent}%` };

interface Series {
  label: Text;
  /// A CSS colour, from the categorical slots in style.css, in their fixed order.
  color: string;
  value: (s: StatsSample) => number | null;
}

/// Rounds the top of the scale up to 1, 2 or 5 times a power of ten.
function niceMax(value: number) {
  if (value <= 0) return 1;
  const power = 10 ** Math.floor(Math.log10(value));
  return [1, 2, 5, 10].map((f) => f * power).find((n) => n >= value) ?? value;
}

function LineChart(props: {
  title: Text;
  hint?: Text;
  unit: string;
  digits?: number;
  samples: StatsSample[];
  series: Series[];
}) {
  const { samples, series, unit } = props;
  const [hovered, setHovered] = useState<number>();
  const titleId = useId();
  const values = samples.flatMap((s) => series.map((line) => line.value(s) ?? 0));
  const max = niceMax(Math.max(...values));
  const x = (i: number) => (samples.length < 2 ? 0 : (i / (samples.length - 1)) * WIDTH);
  const y = (v: number) => HEIGHT - (v / max) * HEIGHT;
  const format = (v: number | null) =>
    v === null ? "–" : `${number(v, props.digits)}${unit ? ` ${unit}` : ""}`;

  // A missing value breaks the line instead of drawing it at zero.
  const path = (line: Series) =>
    samples
      .map((s, i) => {
        const v = line.value(s);
        if (v === null) return "";
        const before = samples[i - 1];
        const previous = before ? line.value(before) : null;
        return `${previous === null ? "M" : "L"}${x(i).toFixed(1)},${y(v).toFixed(1)}`;
      })
      .join("");

  const hover = (event: PointerEvent<SVGSVGElement>) => {
    const box = event.currentTarget.getBoundingClientRect();
    const share = (event.clientX - box.left) / box.width;
    setHovered(Math.round(Math.min(Math.max(share, 0), 1) * (samples.length - 1)));
  };
  const shown = hovered === undefined ? undefined : samples[hovered];
  const first = samples[0];
  const latest = samples[samples.length - 1];
  if (!first || !latest) return null;

  return (
    <figure className="chart" aria-labelledby={titleId}>
      <figcaption id={titleId}>
        <strong>{t(props.title)}</strong>
        {props.hint && <span className="quiet"> {t(props.hint)}</span>}
      </figcaption>
      {series.length > 1 && (
        <ul className="legend">
          {series.map((line) => (
            <li key={line.label}>
              <span className="swatch" style={{ background: line.color }} />
              {t(line.label)}
            </li>
          ))}
        </ul>
      )}
      <div className="plot">
        <span className="axis top">{format(max)}</span>
        <svg
          viewBox={`0 0 ${WIDTH} ${HEIGHT}`}
          preserveAspectRatio="none"
          role="img"
          aria-label={series.map((l) => `${t(l.label)}: ${format(l.value(latest))}`).join(", ")}
          onPointerMove={hover}
          onPointerLeave={() => setHovered(undefined)}
        >
          <line className="grid" x1="0" x2={WIDTH} y1={HEIGHT / 2} y2={HEIGHT / 2} />
          <line className="baseline" x1="0" x2={WIDTH} y1={HEIGHT} y2={HEIGHT} />
          {series.map((line) => (
            <path key={line.label} d={path(line)} stroke={line.color} className="series" />
          ))}
          {hovered !== undefined && (
            <line className="crosshair" x1={x(hovered)} x2={x(hovered)} y1="0" y2={HEIGHT} />
          )}
        </svg>
        {shown && hovered !== undefined && (
          <div className="tooltip" style={tooltipPlace((x(hovered) / WIDTH) * 100)}>
            <div className="quiet">{times.format(shown.time * 1000)}</div>
            {series.map((line) => (
              <div key={line.label}>
                {series.length > 1 && <span className="swatch" style={{ background: line.color }} />}
                {series.length > 1 && `${t(line.label)}: `}
                <strong>{format(line.value(shown))}</strong>
              </div>
            ))}
          </div>
        )}
        <span className="axis bottom">
          <span>{times.format(first.time * 1000)}</span>
          <span>{t("now")}</span>
        </span>
      </div>
      <details>
        <summary>{t("As a table")}</summary>
        <div className="scroll">
          <table>
            <thead>
              <tr>
                <th>{t("Time")}</th>
                {series.map((line) => (
                  <th key={line.label}>{t(line.label)}</th>
                ))}
              </tr>
            </thead>
            <tbody>
              {/* One row a minute is enough to read. */}
              {samples
                .filter((_, i) => (samples.length - 1 - i) % 6 === 0)
                .reverse()
                .map((s) => (
                  <tr key={s.time}>
                    <td>{times.format(s.time * 1000)}</td>
                    {series.map((line) => (
                      <td key={line.label}>{format(line.value(s))}</td>
                    ))}
                  </tr>
                ))}
            </tbody>
          </table>
        </div>
      </details>
    </figure>
  );
}

export function Load() {
  const stats = useData<Stats>("/stats", 10);
  const samples = stats.data?.samples ?? [];
  if (stats.error) return null; // The rest of the overview still works.
  if (samples.length < 2)
    return <p className="quiet">{t("The load of the server is shown here once it has been measured for a little while.")}</p>;
  const total = (value: (s: StatsSample) => number) =>
    samples.reduce((sum, s) => sum + value(s), 0);
  const interval = stats.data?.interval ?? 10;
  const lost = Math.round(total((s) => s.voice_lost_per_second * interval));
  const failed = total((s) => s.failed_logins);
  const latest = samples[samples.length - 1];
  const gigabytes = (mb: number) => number(mb / 1000, 1);

  return (
    <section className="load" aria-label={t("Load during the last hour")}>
      <h2>{t("Load during the last hour")}</h2>
      <dl className="facts">
        <div title={t("Refused, or not delivered because too many talked at once. Should be 0.")}>
          <dt>{t("Lost voice packets")}</dt>
          <dd>{number(lost, 0)}</dd>
        </div>
        <div title={t("Many can mean that somebody is guessing passwords.")}>
          <dt>{t("Failed logins")}</dt>
          <dd>{number(failed, 0)}</dd>
        </div>
        {latest && latest.machine_memory_total_mb > 0 && (
          <div title={t("In use by all programs on the server's machine.")}>
            <dt>{t("Memory of the machine")}</dt>
            <dd>
              {t("{used} of {total} GB", {
                used: gigabytes(latest.machine_memory_used_mb),
                total: gigabytes(latest.machine_memory_total_mb),
              })}
            </dd>
          </div>
        )}
      </dl>
      <div className="charts">
        <LineChart
          title="Connected"
          unit=""
          digits={0}
          samples={samples}
          series={[
            { label: "People", color: "var(--series-1)", value: (s) => s.people },
            { label: "Bots", color: "var(--series-2)", value: (s) => s.bots },
          ]}
        />
        <LineChart
          title="Voice packets"
          hint="per second"
          unit="/s"
          digits={0}
          samples={samples}
          series={[
            { label: "Received", color: "var(--series-1)", value: (s) => s.voice_in_per_second },
            { label: "Sent", color: "var(--series-2)", value: (s) => s.voice_out_per_second },
          ]}
        />
        <LineChart
          title="Time to pass on voice"
          hint="99 % of packets within"
          unit="ms"
          digits={2}
          samples={samples}
          series={[{ label: "99 %", color: "var(--series-1)", value: (s) => s.forward_p99_ms }]}
        />
        <LineChart
          title="Bandwidth"
          unit="kbit/s"
          digits={0}
          samples={samples}
          series={[
            { label: "Shared screens", color: "var(--series-1)", value: (s) => s.screen_kbps },
            { label: "Files through the relay", color: "var(--series-2)", value: (s) => s.relay_kbps },
          ]}
        />
        <LineChart
          title="Processor"
          hint="share of all cores"
          unit="%"
          digits={1}
          samples={samples}
          series={[
            { label: "Server", color: "var(--series-1)", value: (s) => s.cpu_percent },
            { label: "Whole machine", color: "var(--series-2)", value: (s) => s.machine_cpu_percent },
          ]}
        />
        <LineChart
          title="Memory of the server"
          unit="MB"
          digits={0}
          samples={samples}
          series={[{ label: "Server", color: "var(--series-1)", value: (s) => s.memory_mb }]}
        />
        <LineChart
          title="Network"
          hint="of the machine; in Docker, of the container"
          unit="Mbit/s"
          digits={2}
          samples={samples}
          series={[
            { label: "Received", color: "var(--series-1)", value: (s) => s.network_in_mbps },
            { label: "Sent", color: "var(--series-2)", value: (s) => s.network_out_mbps },
          ]}
        />
      </div>
    </section>
  );
}
