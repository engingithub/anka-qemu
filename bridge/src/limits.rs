//! Trusted operator configuration, frozen before the first session.
use anka::anka64::dev_runner::DevelopmentRunConfig;
use std::{env, fs::File, io::Read, sync::LazyLock};

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Limits {
    pub max_modules: u64,
    pub bundle_bytes: u64,
    pub console_bytes: u64,
    pub mirror_bytes: u64,
    pub diagnostic_steps: u64,
    pub kernel_steps: u64,
    pub tool_steps: u64,
    pub stage_steps: u64,
}

pub struct Policy {
    pub app: DevelopmentRunConfig,
    pub board: Limits,
}

pub fn policy() -> Result<&'static Policy, String> {
    static POLICY: LazyLock<Result<Policy, String>> = LazyLock::new(load);
    POLICY.as_ref().map_err(Clone::clone)
}

fn load() -> Result<Policy, String> {
    let selected = env::var_os("ANKA_APPLICATION_RUN_CONFIG").is_some();
    let app = if selected {
        DevelopmentRunConfig::from_environment()?
    } else {
        DevelopmentRunConfig {
            quantum: 32,
            max_rounds: 4096,
            dispatch_limit: 131072,
            ..Default::default()
        }
    };
    let budget = app.dispatch_budget()?;
    let mut board = Limits {
        max_modules: 64,
        bundle_bytes: 4 << 20,
        console_bytes: 65536,
        mirror_bytes: app.virtual_limit,
        diagnostic_steps: 100000,
        kernel_steps: if selected { budget as u64 } else { 100000 },
        tool_steps: 10000000,
        stage_steps: 4000000000,
    };
    if let Some(path) = env::var_os("ANKA_QEMU_CONFIG") {
        let mut text = String::new();
        File::open(path)
            .and_then(|file| file.take(4097).read_to_string(&mut text))
            .map_err(|e| format!("ANKA_QEMU_CONFIG: {e}"))?;
        board.apply(&text)?;
    }
    if board.mirror_bytes > u64::from(u32::MAX) - 4096 || board.mirror_bytes % 4096 != 0 {
        return Err("invalid QEMU mirror_bytes".into());
    }
    Ok(Policy { app, board })
}

impl Limits {
    fn apply(&mut self, text: &str) -> Result<(), String> {
        if text.len() > 4096 {
            return Err("ANKA_QEMU_CONFIG exceeds 4096 bytes".into());
        }
        let mut seen = std::collections::HashSet::new();
        for line in text
            .lines()
            .filter(|s| !s.is_empty() && !s.starts_with('#'))
        {
            let (key, value) = line.split_once('=').ok_or("expected QEMU key=value")?;
            if !seen.insert(key) {
                return Err(format!("duplicate QEMU key {key}"));
            }
            let n = value
                .parse::<u64>()
                .ok()
                .filter(|n| *n != 0 && value.bytes().all(|b| b.is_ascii_digit()))
                .ok_or_else(|| format!("invalid QEMU value for {key}"))?;
            match key {
                "version" if n == 1 => (),
                "max_modules" if n < u32::MAX as u64 => self.max_modules = n,
                "bundle_bytes" if (24..=u32::MAX as u64).contains(&n) && n % 4 == 0 => {
                    self.bundle_bytes = n
                }
                "console_bytes" if n <= 65536 => self.console_bytes = n,
                "mirror_bytes" => self.mirror_bytes = n,
                "diagnostic_steps" => self.diagnostic_steps = n,
                "kernel_steps" => self.kernel_steps = n,
                "tool_steps" => self.tool_steps = n,
                "stage_steps" => self.stage_steps = n,
                _ => return Err(format!("unknown or invalid QEMU setting {key}")),
            }
        }
        if !seen.contains("version") {
            return Err("missing QEMU version".into());
        }
        Ok(())
    }
}
