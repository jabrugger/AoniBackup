use std::collections::{BTreeMap, HashSet};

use jiff::Timestamp;
use serde::Serialize;

use crate::models::RetentionPolicy;

/// Snapshot representation used by the retention planner.
#[derive(Debug, Clone)]
pub struct RetentionCandidate {
    pub id: String,
    pub tree_id: String,
    pub timestamp: Timestamp,
    /// Calendar month string `YYYY-MM` (derived from the snapshot's zoned local time).
    pub year_month: String,
    pub is_partial: bool,
    pub is_parked: bool,
}

/// Deterministic retention decision explaining which snapshots are kept and why.
#[derive(Debug, Clone, Serialize)]
pub struct RetentionPlan {
    pub keep_ids: Vec<String>,
    pub delete_ids: Vec<String>,
    pub monthly_distinct_ids: Vec<String>,
    pub daily_window_ids: Vec<String>,
    pub skipped_reason: Option<String>,
}

/// Compute which snapshots to keep vs delete under AoniBackup's retention rules:
///
/// 1. **Safety gate:** If `current_run_clean` is `false` (partial or failed), ZERO snapshots
///    are deleted — previous verified snapshots are preserved intact.
/// 2. **Parked snapshots:** Always kept.
/// 3. **Daily window:** All snapshots within `daily_min_days` of `now` are kept, plus the
///    newest verified snapshot overall (even if older than the daily window).
/// 4. **Distinct monthly versions (`monthly_distinct_keep`):**
///    - Only **verified** (non-partial) snapshots participate in monthly promotion.
///    - For each calendar month `YYYY-MM`, select the latest verified snapshot of that month.
///    - Walk months chronologically and emit a distinct monthly version **only when its
///      `tree_id` differs from the previously emitted monthly version** (no duplicates when
///      nothing changed, and no time-based expiry when idle).
///    - Keep the most recent `monthly_distinct_keep` distinct monthly versions.
pub fn plan_retention(
    candidates: &[RetentionCandidate],
    policy: &RetentionPolicy,
    now: Timestamp,
    current_run_clean: bool,
) -> RetentionPlan {
    if !current_run_clean {
        return RetentionPlan {
            keep_ids: candidates.iter().map(|c| c.id.clone()).collect(),
            delete_ids: Vec::new(),
            monthly_distinct_ids: Vec::new(),
            daily_window_ids: Vec::new(),
            skipped_reason: Some(
                "Current run was partial or failed; skipping snapshot rotation to preserve verified history.".into(),
            ),
        };
    }

    let mut keep_set: HashSet<String> = HashSet::new();
    let mut daily_window_ids = Vec::new();
    let mut monthly_distinct_ids = Vec::new();

    // 1. Always preserve parked snapshots.
    for c in candidates {
        if c.is_parked {
            keep_set.insert(c.id.clone());
        }
    }

    // 2. Daily minimum window (by age in seconds from `now`).
    let min_window_secs = i64::from(policy.daily_min_days) * 86_400;
    let cutoff_secs = now.as_second().saturating_sub(min_window_secs);

    for c in candidates {
        if c.timestamp.as_second() >= cutoff_secs {
            keep_set.insert(c.id.clone());
            daily_window_ids.push(c.id.clone());
        }
    }

    // Always keep the newest verified snapshot even if older than `daily_min_days`.
    if let Some(newest_verified) = candidates
        .iter()
        .filter(|c| !c.is_partial)
        .max_by_key(|c| c.timestamp)
    {
        keep_set.insert(newest_verified.id.clone());
    }

    // 3. Distinct monthly versions (verified snapshots only).
    if policy.monthly_distinct_keep > 0 {
        // Group verified snapshots by YYYY-MM (BTreeMap keeps months sorted chronologically).
        let mut latest_per_month: BTreeMap<&str, &RetentionCandidate> = BTreeMap::new();
        for c in candidates.iter().filter(|c| !c.is_partial) {
            latest_per_month
                .entry(c.year_month.as_str())
                .and_modify(|existing| {
                    if c.timestamp > existing.timestamp {
                        *existing = c;
                    }
                })
                .or_insert(c);
        }

        // Deduplicate consecutive identical content states (`tree_id`).
        let mut distinct_chain: Vec<&RetentionCandidate> = Vec::new();
        for (_ym, snap) in latest_per_month {
            let changed = match distinct_chain.last() {
                None => true,
                Some(prev) => prev.tree_id != snap.tree_id,
            };
            if changed {
                distinct_chain.push(snap);
            }
        }

        // Keep the most recent `monthly_distinct_keep` distinct monthly versions.
        let keep_count = policy.monthly_distinct_keep as usize;
        let start = distinct_chain.len().saturating_sub(keep_count);
        for snap in &distinct_chain[start..] {
            keep_set.insert(snap.id.clone());
            monthly_distinct_ids.push(snap.id.clone());
        }
    }

    let mut keep_ids = Vec::new();
    let mut delete_ids = Vec::new();
    for c in candidates {
        if keep_set.contains(&c.id) {
            keep_ids.push(c.id.clone());
        } else {
            delete_ids.push(c.id.clone());
        }
    }

    RetentionPlan {
        keep_ids,
        delete_ids,
        monthly_distinct_ids,
        daily_window_ids,
        skipped_reason: None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn mk_snap(id: &str, tree: &str, iso: &str, partial: bool) -> RetentionCandidate {
        let ts: Timestamp = iso.parse().unwrap();
        let ym = iso[..7].to_string();
        RetentionCandidate {
            id: id.to_string(),
            tree_id: tree.to_string(),
            timestamp: ts,
            year_month: ym,
            is_partial: partial,
            is_parked: false,
        }
    }

    #[test]
    fn partial_run_never_deletes_anything() {
        let now: Timestamp = "2026-12-01T12:00:00Z".parse().unwrap();
        let snaps = vec![
            mk_snap("old1", "t1", "2025-01-15T12:00:00Z", false),
            mk_snap("old2", "t2", "2025-02-15T12:00:00Z", false),
        ];
        let policy = RetentionPolicy {
            daily_min_days: 35,
            monthly_distinct_keep: 1,
            auto_prune: true,
        };
        let plan = plan_retention(&snaps, &policy, now, false);
        assert!(plan.delete_ids.is_empty());
        assert_eq!(plan.keep_ids.len(), 2);
        assert!(plan.skipped_reason.is_some());
    }

    #[test]
    fn unchanged_months_do_not_evict_older_distinct_versions() {
        let now: Timestamp = "2026-12-01T12:00:00Z".parse().unwrap();
        let snaps = vec![
            // 3 distinct monthly states early on
            mk_snap("m1", "tree-A", "2026-01-20T12:00:00Z", false),
            mk_snap("m2", "tree-B", "2026-02-20T12:00:00Z", false),
            mk_snap("m3", "tree-C", "2026-03-20T12:00:00Z", false),
            // 5 subsequent months with NO changes (still tree-C)
            mk_snap("m4", "tree-C", "2026-04-20T12:00:00Z", false),
            mk_snap("m5", "tree-C", "2026-05-20T12:00:00Z", false),
            mk_snap("m6", "tree-C", "2026-06-20T12:00:00Z", false),
            mk_snap("m7", "tree-C", "2026-07-20T12:00:00Z", false),
            mk_snap("m8", "tree-C", "2026-08-20T12:00:00Z", false),
            // Recent daily within 35 days
            mk_snap("recent", "tree-C", "2026-11-28T12:00:00Z", false),
        ];

        let policy = RetentionPolicy {
            daily_min_days: 35,
            monthly_distinct_keep: 3,
            auto_prune: true,
        };

        let plan = plan_retention(&snaps, &policy, now, true);
        // Must keep m1 (tree-A), m2 (tree-B), m3 (tree-C) as the 3 distinct monthly versions,
        // plus `recent` in daily window. Duplicate unchanged months m4..m8 can be pruned!
        assert_eq!(plan.monthly_distinct_ids, vec!["m1", "m2", "m3"]);
        assert!(plan.keep_ids.contains(&"m1".to_string()));
        assert!(plan.keep_ids.contains(&"m2".to_string()));
        assert!(plan.keep_ids.contains(&"m3".to_string()));
        assert!(plan.keep_ids.contains(&"recent".to_string()));
        assert_eq!(plan.delete_ids, vec!["m4", "m5", "m6", "m7", "m8"]);
    }

    #[test]
    fn partial_snapshots_are_never_promoted_to_monthly() {
        let now: Timestamp = "2026-12-01T12:00:00Z".parse().unwrap();
        let snaps = vec![
            mk_snap("ok_jan", "tree-A", "2026-01-10T12:00:00Z", false),
            mk_snap("partial_jan", "tree-A-broken", "2026-01-25T12:00:00Z", true),
            mk_snap("ok_nov", "tree-B", "2026-11-25T12:00:00Z", false),
        ];
        let policy = RetentionPolicy {
            daily_min_days: 35,
            monthly_distinct_keep: 6,
            auto_prune: true,
        };
        let plan = plan_retention(&snaps, &policy, now, true);
        assert_eq!(plan.monthly_distinct_ids, vec!["ok_jan", "ok_nov"]);
        assert_eq!(plan.delete_ids, vec!["partial_jan"]);
    }
}
