use jiff::civil::Date;
use jiff::tz::TimeZone;
use jiff::{Span, Timestamp};

use crate::models::ScheduleConfig;

fn shift(date: Date, days: i64) -> Option<Date> {
    date.checked_add(Span::new().days(days)).ok()
}

fn slot_on(date: Date, hour: u8, minute: u8, tz: &TimeZone) -> Option<Timestamp> {
    let dt = date.at(hour.min(23) as i8, minute.min(59) as i8, 0, 0);
    dt.to_zoned(tz.clone()).ok().map(|z| z.timestamp())
}

fn slot_time(schedule: &ScheduleConfig) -> Option<(u8, u8)> {
    match schedule {
        ScheduleConfig::Daily { hour, minute } => Some((*hour, *minute)),
        ScheduleConfig::Weekly { hour, minute, .. } => Some((*hour, *minute)),
        _ => None,
    }
}

fn day_allowed(schedule: &ScheduleConfig, date: Date) -> bool {
    match schedule {
        ScheduleConfig::Weekly { days, .. } => {
            let iso = date.weekday().to_monday_one_offset() as u8;
            days.contains(&iso)
        }
        _ => true,
    }
}

/// Most recent calendar slot (daily/weekly) at or before `now`.
pub fn last_slot_at_or_before(
    schedule: &ScheduleConfig,
    now: Timestamp,
    tz: &TimeZone,
) -> Option<Timestamp> {
    let (hour, minute) = slot_time(schedule)?;
    let today = now.to_zoned(tz.clone()).date();
    for back in 0..=7i64 {
        let d = shift(today, -back)?;
        if !day_allowed(schedule, d) {
            continue;
        }
        if let Some(s) = slot_on(d, hour, minute, tz) {
            if s <= now {
                return Some(s);
            }
        }
    }
    None
}

/// First calendar slot (daily/weekly) strictly after `now`.
pub fn next_slot_after(schedule: &ScheduleConfig, now: Timestamp, tz: &TimeZone) -> Option<Timestamp> {
    let (hour, minute) = slot_time(schedule)?;
    let today = now.to_zoned(tz.clone()).date();
    for fwd in 0..=8i64 {
        let d = shift(today, fwd)?;
        if !day_allowed(schedule, d) {
            continue;
        }
        if let Some(s) = slot_on(d, hour, minute, tz) {
            if s > now {
                return Some(s);
            }
        }
    }
    None
}

fn reference_time(last_run: Option<Timestamp>, created_at: Timestamp) -> Timestamp {
    match last_run {
        Some(l) if l > created_at => l,
        _ => created_at,
    }
}

/// Whether a task must run now.
///
/// - Daily/Weekly: due when the latest scheduled slot is newer than both the last run and the
///   task creation time. This also catches up **missed backups** (PC off/asleep at slot time)
///   exactly once, without replaying every missed day.
/// - Interval: due when `minutes` elapsed since the last run (or since creation).
/// - Manual: never.
pub fn is_due(
    schedule: &ScheduleConfig,
    last_run: Option<Timestamp>,
    created_at: Timestamp,
    now: Timestamp,
    tz: &TimeZone,
) -> bool {
    let reference = reference_time(last_run, created_at);
    match schedule {
        ScheduleConfig::Manual => false,
        ScheduleConfig::Interval { minutes } => {
            if *minutes == 0 {
                return false;
            }
            match reference.checked_add(Span::new().minutes(i64::from(*minutes))) {
                Ok(t) => now >= t,
                Err(_) => false,
            }
        }
        _ => last_slot_at_or_before(schedule, now, tz)
            .map(|s| s > reference)
            .unwrap_or(false),
    }
}

/// Next expected run time (returns `now` when the task is already due/pending).
pub fn next_run(
    schedule: &ScheduleConfig,
    last_run: Option<Timestamp>,
    created_at: Timestamp,
    now: Timestamp,
    tz: &TimeZone,
) -> Option<Timestamp> {
    if is_due(schedule, last_run, created_at, now, tz) {
        return Some(now);
    }
    match schedule {
        ScheduleConfig::Manual => None,
        ScheduleConfig::Interval { minutes } => reference_time(last_run, created_at)
            .checked_add(Span::new().minutes(i64::from(*minutes)))
            .ok(),
        _ => next_slot_after(schedule, now, tz),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ts(s: &str) -> Timestamp {
        s.parse().unwrap()
    }

    #[test]
    fn daily_due_after_slot_and_only_once() {
        let tz = TimeZone::UTC;
        let s = ScheduleConfig::Daily { hour: 18, minute: 0 };
        let created = ts("2026-12-01T10:00:00Z");

        assert!(!is_due(&s, None, created, ts("2026-12-01T17:59:00Z"), &tz));
        assert!(is_due(&s, None, created, ts("2026-12-01T18:01:00Z"), &tz));

        let last = Some(ts("2026-12-01T18:01:30Z"));
        assert!(!is_due(&s, last, created, ts("2026-12-01T23:00:00Z"), &tz));
        assert!(is_due(&s, last, created, ts("2026-12-02T18:00:30Z"), &tz));
    }

    #[test]
    fn daily_created_after_slot_waits_until_tomorrow() {
        let tz = TimeZone::UTC;
        let s = ScheduleConfig::Daily { hour: 18, minute: 0 };
        let created = ts("2026-12-01T19:00:00Z");
        let now = ts("2026-12-01T20:00:00Z");
        assert!(!is_due(&s, None, created, now, &tz));
        assert_eq!(next_run(&s, None, created, now, &tz), Some(ts("2026-12-02T18:00:00Z")));
    }

    #[test]
    fn daily_catches_up_missed_backup_once() {
        let tz = TimeZone::UTC;
        let s = ScheduleConfig::Daily { hour: 18, minute: 0 };
        let created = ts("2026-11-01T10:00:00Z");
        let last = Some(ts("2026-11-28T18:05:00Z"));
        assert!(is_due(&s, last, created, ts("2026-12-01T09:00:00Z"), &tz));
    }

    #[test]
    fn weekly_respects_selected_days() {
        let tz = TimeZone::UTC;
        // 2026-12-01 is a Tuesday; schedule every Monday at 10:00.
        let s = ScheduleConfig::Weekly { days: vec![1], hour: 10, minute: 0 };
        let created = ts("2026-11-20T10:00:00Z");
        let now = ts("2026-12-01T12:00:00Z");

        assert!(!is_due(&s, Some(ts("2026-11-30T10:05:00Z")), created, now, &tz));
        assert_eq!(
            next_run(&s, Some(ts("2026-11-30T10:05:00Z")), created, now, &tz),
            Some(ts("2026-12-07T10:00:00Z"))
        );
        assert!(is_due(&s, Some(ts("2026-11-23T10:05:00Z")), created, now, &tz));
    }

    #[test]
    fn interval_and_manual() {
        let tz = TimeZone::UTC;
        let s = ScheduleConfig::Interval { minutes: 60 };
        let created = ts("2026-12-01T08:00:00Z");
        let last = Some(ts("2026-12-01T10:00:00Z"));
        assert!(!is_due(&s, last, created, ts("2026-12-01T10:59:00Z"), &tz));
        assert!(is_due(&s, last, created, ts("2026-12-01T11:00:00Z"), &tz));

        let m = ScheduleConfig::Manual;
        assert!(!is_due(&m, None, created, ts("2030-01-01T00:00:00Z"), &tz));
        assert_eq!(next_run(&m, None, created, ts("2030-01-01T00:00:00Z"), &tz), None);
    }
}
