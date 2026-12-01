use aoni_core::ScheduleConfig;
use jiff::Timestamp;
use jiff::tz::TimeZone;

pub const WEEKDAYS: &[(u8, &str)] = &[
    (1, "Lu"),
    (2, "Ma"),
    (3, "Mi"),
    (4, "Ju"),
    (5, "Vi"),
    (6, "Sá"),
    (7, "Do"),
];

pub fn format_bytes(bytes: u64) -> String {
    const UNITS: [&str; 5] = ["B", "KiB", "MiB", "GiB", "TiB"];
    let mut val = bytes as f64;
    let mut idx = 0;
    while val >= 1024.0 && idx < UNITS.len() - 1 {
        val /= 1024.0;
        idx += 1;
    }
    if idx == 0 {
        format!("{bytes} B")
    } else {
        format!("{val:.2} {}", UNITS[idx])
    }
}

pub fn format_duration_ms(ms: f64) -> String {
    if ms < 1000.0 {
        format!("{ms:.0} ms")
    } else {
        let s = ms / 1000.0;
        if s < 60.0 {
            format!("{s:.2} s")
        } else {
            let m = (s / 60.0).floor() as u64;
            let rem = (s % 60.0).round() as u64;
            format!("{m}m {rem}s")
        }
    }
}

pub fn format_timestamp_local(raw: &str) -> String {
    let cleaned = raw.split('[').next().unwrap_or(raw);
    if let Ok(ts) = cleaned.parse::<Timestamp>() {
        let z = ts.to_zoned(TimeZone::system());
        return format!(
            "{:02}/{:02}/{:04} {:02}:{:02}:{:02}",
            z.day(),
            z.month(),
            z.year(),
            z.hour(),
            z.minute(),
            z.second()
        );
    }
    raw.to_string()
}

pub fn describe_schedule(s: &ScheduleConfig) -> String {
    match s {
        ScheduleConfig::Manual => "Manual".to_string(),
        ScheduleConfig::Daily { hour, minute } => format!("Diario {:02}:{:02}", hour, minute),
        ScheduleConfig::Weekly { days, hour, minute } => {
            let mut sorted = days.clone();
            sorted.sort_unstable();
            let labels: Vec<&str> = sorted
                .iter()
                .filter_map(|d| WEEKDAYS.iter().find(|(iso, _)| iso == d).map(|(_, l)| *l))
                .collect();
            let days_txt = if labels.is_empty() {
                "sin días".to_string()
            } else {
                labels.join(" ")
            };
            format!("Semanal ({days_txt}) {:02}:{:02}", hour, minute)
        }
        ScheduleConfig::Interval { minutes } => {
            if *minutes >= 60 && *minutes % 60 == 0 {
                format!("Cada {} h", minutes / 60)
            } else {
                format!("Cada {minutes} min")
            }
        }
    }
}
