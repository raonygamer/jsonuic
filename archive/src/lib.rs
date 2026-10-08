//! Private C ABI. All returned slices belong to the archive until ba_close.
use std::{panic::catch_unwind, ptr, slice};
pub struct Archive(Vec<(String, Vec<u8>)>);
const LIMIT: usize = 512 * 1024 * 1024;
fn validate(bytes: &[u8]) -> Result<(), String> {
    if bytes.len() < 16 {
        return Err("Truncated brarchive header".into());
    }
    let u32_at = |n| u32::from_le_bytes(bytes[n..n + 4].try_into().unwrap()) as usize;
    if bytes[..8] != 0x267052A0B125277Du64.to_le_bytes() || u32_at(12) != 1 {
        return Err("Unsupported brarchive magic or version (expected v1)".into());
    }
    let count = u32_at(8);
    if count > (bytes.len() - 16) / 256 {
        return Err("Truncated brarchive table".into());
    }
    let base = 16 + count * 256;
    let mut total = 0usize;
    for i in 0..count {
        let at = 16 + i * 256;
        if bytes[at] > 247 {
            return Err("Invalid brarchive name length".into());
        }
        let offset = u32_at(at + 248);
        let len = u32_at(at + 252);
        if offset > bytes.len() - base || len > bytes.len() - base - offset {
            return Err("Truncated brarchive payload".into());
        }
        total = total.checked_add(len).ok_or("brarchive size overflow")?;
        if total > LIMIT {
            return Err("brarchive decoded data exceeds 512 MiB".into());
        }
    }
    Ok(())
}
// Error bytes are copied into the caller-owned buffer; no allocator crosses the ABI.
#[no_mangle]
pub unsafe extern "C" fn ba_open(
    data: *const u8,
    len: usize,
    error: *mut u8,
    capacity: usize,
) -> *mut Archive {
    let result = catch_unwind(|| {
        if data.is_null() || len > LIMIT {
            return Err("Invalid brarchive input or size exceeds 512 MiB".to_string());
        }
        let bytes = slice::from_raw_parts(data, len);
        validate(bytes)?;
        brarchive::deserialize(bytes)
            .map(Archive)
            .map_err(|e| e.to_string())
    })
    .unwrap_or_else(|_| Err("brarchive decoder panicked".into()));
    match result {
        Ok(archive) => Box::into_raw(Box::new(archive)),
        Err(message) => {
            if !error.is_null() && capacity > 0 {
                let count = message.len().min(capacity - 1);
                ptr::copy_nonoverlapping(message.as_ptr(), error, count);
                *error.add(count) = 0;
            }
            ptr::null_mut()
        }
    }
}
#[no_mangle]
pub unsafe extern "C" fn ba_count(archive: *const Archive) -> usize {
    (*archive).0.len()
}
#[no_mangle]
pub unsafe extern "C" fn ba_entry(
    archive: *const Archive,
    index: usize,
    name: *mut *const u8,
    name_len: *mut usize,
    data: *mut *const u8,
    len: *mut usize,
) -> bool {
    let Some((n, d)) = (&(*archive).0).get(index) else {
        return false;
    };
    *name = n.as_ptr();
    *name_len = n.len();
    *data = d.as_ptr();
    *len = d.len();
    true
}
#[no_mangle]
pub unsafe extern "C" fn ba_close(archive: *mut Archive) {
    if !archive.is_null() {
        drop(Box::from_raw(archive));
    }
}
