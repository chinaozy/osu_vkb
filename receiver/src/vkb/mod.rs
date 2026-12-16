pub mod linux_uinput;

use std::io;

/// Cross-platform abstraction for virtual 2-key keyboard injection.
pub trait VirtualKeyboard: Send {
    fn set_keys(&mut self, k1_down: bool, k2_down: bool) -> io::Result<()>;
}

/// No-op virtual keyboard for `--dry-run` testing without /dev/uinput.
pub struct DryRunKeyboard;

impl VirtualKeyboard for DryRunKeyboard {
    fn set_keys(&mut self, _k1_down: bool, _k2_down: bool) -> io::Result<()> {
        Ok(())
    }
}

/// Maps human-readable key names (e.g., "z", "x", "KEY_A") to Linux evdev keycodes.
pub fn parse_key_code(name: &str) -> Result<u16, String> {
    let norm = name.trim().to_ascii_uppercase();
    let key = norm.strip_prefix("KEY_").unwrap_or(&norm);
    match key {
        "Z" => Ok(44),
        "X" => Ok(45),
        "C" => Ok(46),
        "V" => Ok(47),
        "A" => Ok(30),
        "S" => Ok(31),
        "D" => Ok(32),
        "F" => Ok(33),
        "Q" => Ok(16),
        "W" => Ok(17),
        "E" => Ok(18),
        "R" => Ok(19),
        "J" => Ok(36),
        "K" => Ok(37),
        "L" => Ok(38),
        "SPACE" => Ok(57),
        "ENTER" => Ok(28),
        "LEFT" => Ok(105),
        "RIGHT" => Ok(106),
        _ => key
            .parse::<u16>()
            .map_err(|_| format!("Unsupported key name '{name}'. Use Z/X/A/S/D/F/C/V/... or numeric Linux KEY_* code.")),
    }
}

#[cfg(test)]
mod tests {
    use super::parse_key_code;

    #[test]
    fn parses_key_names() {
        assert_eq!(parse_key_code("z").unwrap(), 44);
        assert_eq!(parse_key_code("KEY_X").unwrap(), 45);
        assert_eq!(parse_key_code("44").unwrap(), 44);
        assert!(parse_key_code("UNKNOWN_KEY").is_err());
    }
}
