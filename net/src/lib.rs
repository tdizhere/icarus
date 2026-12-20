//! Icarus net C/Rust ABI foundation (TKT-021).
//! Fixed-size, caller-owned envelopes; no network stack and no dependencies.

use core::ffi::c_char;
use std::panic::{catch_unwind, AssertUnwindSafe};

pub const ICARUS_NET_ABI_VERSION: u32 = 1;
pub const ICARUS_NET_TARGET_MAX: usize = 256;
pub const ICARUS_NET_ACTION_MAX: u32 = 9;

#[repr(i32)]
#[derive(Copy, Clone, Debug, PartialEq, Eq)]
pub enum IcarusNetStatus {
    Ok = 0,
    NullPointer = 1,
    StructSize = 2,
    AbiVersion = 3,
    ReservedNonzero = 4,
    ActionRange = 5,
    IntentZero = 6,
    TargetLenRange = 7,
    TargetNul = 8,
    TargetLenMismatch = 9,
    TargetUtf8 = 10,
    TargetControl = 11,
    InternalError = 12,
}

#[repr(C)]
#[derive(Copy, Clone)]
pub struct IcarusActionEnvelope {
    pub struct_size: u32,
    pub abi_version: u32,
    pub action: u32,
    pub reserved0: u32,
    pub intent_id: u64,
    pub target_len: u32,
    pub reserved1: u32,
    pub target: [c_char; ICARUS_NET_TARGET_MAX],
}

const _: () = {
    assert!(core::mem::size_of::<IcarusActionEnvelope>() == 288);
    assert!(core::mem::align_of::<IcarusActionEnvelope>() == 8);
};

fn validate_envelope(env: &IcarusActionEnvelope) -> IcarusNetStatus {
    if env.struct_size != core::mem::size_of::<IcarusActionEnvelope>() as u32 {
        return IcarusNetStatus::StructSize;
    }
    if env.abi_version != ICARUS_NET_ABI_VERSION {
        return IcarusNetStatus::AbiVersion;
    }
    if env.reserved0 != 0 || env.reserved1 != 0 {
        return IcarusNetStatus::ReservedNonzero;
    }
    if env.action > ICARUS_NET_ACTION_MAX {
        return IcarusNetStatus::ActionRange;
    }
    if env.intent_id == 0 {
        return IcarusNetStatus::IntentZero;
    }
    if env.target_len == 0 || (env.target_len as usize) >= ICARUS_NET_TARGET_MAX {
        return IcarusNetStatus::TargetLenRange;
    }

    // Locate first NUL inside the fixed buffer; reject unterminated buffers.
    let mut first_nul: Option<usize> = None;
    for i in 0..ICARUS_NET_TARGET_MAX {
        let byte = env.target[i] as u8;
        if byte == 0 {
            first_nul = Some(i);
            break;
        }
    }
    let nul_index = match first_nul {
        Some(i) => i,
        None => return IcarusNetStatus::TargetNul,
    };
    if nul_index != env.target_len as usize {
        return IcarusNetStatus::TargetLenMismatch;
    }

    let mut bytes = [0u8; ICARUS_NET_TARGET_MAX];
    for i in 0..nul_index {
        bytes[i] = env.target[i] as u8;
    }
    let text = match core::str::from_utf8(&bytes[..nul_index]) {
        Ok(s) => s,
        Err(_) => return IcarusNetStatus::TargetUtf8,
    };
    if text.chars().any(|c| c.is_control()) {
        return IcarusNetStatus::TargetControl;
    }
    IcarusNetStatus::Ok
}

#[no_mangle]
pub extern "C" fn icarus_net_abi_version() -> u32 {
    ICARUS_NET_ABI_VERSION
}

#[no_mangle]
pub extern "C" fn icarus_net_validate_action(
    env: *const IcarusActionEnvelope,
) -> IcarusNetStatus {
    if env.is_null() {
        return IcarusNetStatus::NullPointer;
    }
    match catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: contract requires env to point to a valid aligned full struct.
        let copy = unsafe { core::ptr::read(env) };
        validate_envelope(&copy)
    })) {
        Ok(status) => status,
        Err(_) => IcarusNetStatus::InternalError,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn valid() -> IcarusActionEnvelope {
        let mut target = [0 as c_char; ICARUS_NET_TARGET_MAX];
        for (i, b) in b"C:\\skydive_sandbox\\note.txt".iter().enumerate() {
            target[i] = *b as c_char;
        }
        IcarusActionEnvelope {
            struct_size: core::mem::size_of::<IcarusActionEnvelope>() as u32,
            abi_version: ICARUS_NET_ABI_VERSION,
            action: 2,
            reserved0: 0,
            intent_id: 7,
            target_len: 27,
            reserved1: 0,
            target,
        }
    }

    #[test]
    fn version_and_layout() {
        assert_eq!(icarus_net_abi_version(), 1);
        assert_eq!(core::mem::size_of::<IcarusActionEnvelope>(), 288);
    }

    #[test]
    fn accepts_valid_envelope() {
        let e = valid();
        assert_eq!(validate_envelope(&e), IcarusNetStatus::Ok);
    }

    #[test]
    fn accepts_max_length_and_utf8() {
        let mut e = valid();
        for i in 0..255 {
            e.target[i] = b'a' as c_char;
        }
        e.target[255] = 0;
        e.target_len = 255;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::Ok);

        let utf8 = "caf\u{00e9}";
        let mut e2 = valid();
        e2.target.fill(0);
        for (i, b) in utf8.as_bytes().iter().enumerate() {
            e2.target[i] = *b as c_char;
        }
        e2.target_len = utf8.len() as u32;
        assert_eq!(validate_envelope(&e2), IcarusNetStatus::Ok);
    }

    #[test]
    fn rejects_null_and_header_mismatches() {
        assert_eq!(icarus_net_validate_action(core::ptr::null()), IcarusNetStatus::NullPointer);
        let mut e = valid();
        e.struct_size += 1;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::StructSize);
        let mut e = valid();
        e.abi_version = 2;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::AbiVersion);
        let mut e = valid();
        e.reserved0 = 1;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::ReservedNonzero);
        let mut e = valid();
        e.reserved1 = 1;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::ReservedNonzero);
    }

    #[test]
    fn rejects_field_bounds() {
        let mut e = valid();
        e.action = 10;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::ActionRange);
        let mut e = valid();
        e.intent_id = 0;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::IntentZero);
        let mut e = valid();
        e.target_len = 0;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::TargetLenRange);
        let mut e = valid();
        e.target_len = 256;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::TargetLenRange);
    }

    #[test]
    fn rejects_target_faults() {
        let mut e = valid();
        e.target.fill(b'a' as c_char);
        assert_eq!(validate_envelope(&e), IcarusNetStatus::TargetNul);

        let mut e = valid();
        e.target_len = 26;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::TargetLenMismatch);

        let mut e = valid();
        e.target[0] = 0xFFu8 as c_char;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::TargetUtf8);

        let mut e = valid();
        e.target[4] = b'\n' as c_char;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::TargetControl);

        let mut e = valid();
        e.target[4] = 0x7Fu8 as c_char;
        assert_eq!(validate_envelope(&e), IcarusNetStatus::TargetControl);
    }
}
