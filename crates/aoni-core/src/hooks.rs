use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

use anyhow::{Context, Result};
use serde::Serialize;

use crate::models::HookConfig;

/// Variable context expanded inside hook arguments (`{TASK_ID}`, `{TASK_NAME}`, etc.).
#[derive(Debug, Clone, Default)]
pub struct HookContext {
    pub task_id: String,
    pub task_name: String,
    pub run_id: String,
    pub status: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum HookStatus {
    Ok,
    Partial,
    Failed,
    TimedOut,
}

#[derive(Debug, Clone, Serialize)]
pub struct HookOutcome {
    pub command: String,
    pub status: HookStatus,
    pub exit_code: Option<i32>,
    pub stdout: String,
    pub stderr: String,
    pub duration_ms: u128,
}

fn expand_arg(arg: &str, ctx: &HookContext) -> String {
    arg.replace("{TASK_ID}", &ctx.task_id)
        .replace("{TASK_NAME}", &ctx.task_name)
        .replace("{RUN_ID}", &ctx.run_id)
        .replace("{STATUS}", &ctx.status)
}

/// Execute a single pre/post hook with timeout and exit-code classification.
pub fn run_hook(hook: &HookConfig, ctx: &HookContext) -> Result<HookOutcome> {
    let start = Instant::now();
    let expanded_args: Vec<String> = hook.args.iter().map(|a| expand_arg(a, ctx)).collect();

    let mut child = Command::new(&hook.command)
        .args(&expanded_args)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .with_context(|| format!("failed to launch hook '{}'", hook.command))?;

    let timeout = Duration::from_secs(hook.timeout_secs.max(1));

    // Poll until process finishes or timeout elapses.
    loop {
        if let Some(_status) = child.try_wait()? {
            let output = child.wait_with_output()?;
            let code = output.status.code();
            let stdout = String::from_utf8_lossy(&output.stdout).trim().to_string();
            let stderr = String::from_utf8_lossy(&output.stderr).trim().to_string();

            let status = match code {
                Some(0) => HookStatus::Ok,
                Some(c) if hook.partial_exit_codes.contains(&c) => HookStatus::Partial,
                _ => HookStatus::Failed,
            };

            return Ok(HookOutcome {
                command: hook.command.clone(),
                status,
                exit_code: code,
                stdout,
                stderr,
                duration_ms: start.elapsed().as_millis(),
            });
        }

        if start.elapsed() >= timeout {
            let _ = child.kill();
            let output = child.wait_with_output().ok();
            let stdout = output
                .as_ref()
                .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
                .unwrap_or_default();
            let stderr = output
                .as_ref()
                .map(|o| String::from_utf8_lossy(&o.stderr).trim().to_string())
                .unwrap_or_default();

            return Ok(HookOutcome {
                command: hook.command.clone(),
                status: HookStatus::TimedOut,
                exit_code: None,
                stdout,
                stderr,
                duration_ms: start.elapsed().as_millis(),
            });
        }

        std::thread::sleep(Duration::from_millis(50));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hook_interprets_ok_partial_and_failed_exit_codes() {
        let ctx = HookContext {
            task_id: "t1".into(),
            task_name: "Demo".into(),
            run_id: "r1".into(),
            status: "running".into(),
        };

        #[cfg(windows)]
        let (cmd, mk_args) = (
            "cmd.exe",
            |code: i32| vec!["/C".to_string(), format!("echo {{TASK_NAME}} & exit /B {code}")],
        );
        #[cfg(not(windows))]
        let (cmd, mk_args) = (
            "sh",
            |code: i32| vec!["-c".to_string(), format!("echo {{TASK_NAME}}; exit {code}")],
        );

        let ok_hook = HookConfig {
            command: cmd.into(),
            args: mk_args(0),
            timeout_secs: 10,
            partial_exit_codes: vec![2],
            cancel_on_error: true,
            skip_on_error: true,
        };
        let r_ok = run_hook(&ok_hook, &ctx).unwrap();
        assert_eq!(r_ok.status, HookStatus::Ok);
        assert_eq!(r_ok.exit_code, Some(0));
        assert!(r_ok.stdout.contains("Demo"));

        let partial_hook = HookConfig {
            args: mk_args(2),
            ..ok_hook.clone()
        };
        let r_partial = run_hook(&partial_hook, &ctx).unwrap();
        assert_eq!(r_partial.status, HookStatus::Partial);
        assert_eq!(r_partial.exit_code, Some(2));

        let fail_hook = HookConfig {
            args: mk_args(1),
            ..ok_hook
        };
        let r_fail = run_hook(&fail_hook, &ctx).unwrap();
        assert_eq!(r_fail.status, HookStatus::Failed);
        assert_eq!(r_fail.exit_code, Some(1));
    }
}
