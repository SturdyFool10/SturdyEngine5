//! The engine's universal dynamic value for Rust: what two pieces of game code written in different languages hand each other.
//!
//! A Lua script calling a Rust system, a Go plugin answering a Python script: every such call crosses the C ABI as bytes
//! (`sturdy_script_call`, `sturdy_script_send`, `sturdy_script_publish`, host functions), and this module reads and writes the bytes. The format is
//! documented in `Foundation/src/Foundation/Value.hpp` (C++ is the reference); every language's codec is checked against
//! `FFI/tests/bindings/value_vectors.txt`. Dependency-free, like the rest of this crate.
//!
//! ```
//! use sturdy_script::value::Value;
//!
//! let request = Value::map().with("target", "enemy.7").with("damage", 12.5).with("tags", Value::array().pushed("fire").pushed("dot"));
//! let bytes = request.encode().unwrap();
//! assert!(Value::looks_encoded(&bytes));
//! assert_eq!(Value::decode(&bytes).unwrap(), request);
//! ```

use std::fmt;

/// The four bytes that start every encoded Value. The first can never begin valid UTF-8 text.
pub const MAGIC: [u8; 4] = [0xF0, 0x53, 0x56, 0x01];
/// The deepest nesting accepted (the outermost container is depth 0).
pub const MAX_DEPTH: u32 = 64;

/// A dynamically typed value that crosses language boundaries as bytes.
#[derive(Debug, Clone, PartialEq)]
pub enum Value {
    Nil,
    Bool(bool),
    Int(i64),
    Float(f64),
    /// UTF-8.
    String(String),
    Bytes(Vec<u8>),
    Array(Vec<Value>),
    /// Ordered key/value pairs; keys are unique (encoding and decoding both refuse a repeated key).
    Map(Vec<(String, Value)>),
}

/// Why a byte string is not a [`Value`].
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ValueError {
    pub message: String,
    /// Offset into the input where it was noticed.
    pub offset: usize,
}

impl fmt::Display for ValueError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{} (at byte {})", self.message, self.offset)
    }
}

impl std::error::Error for ValueError {}

fn err<T>(message: &str, offset: usize) -> Result<T, ValueError> {
    Err(ValueError { message: message.to_string(), offset })
}

impl From<bool> for Value {
    fn from(v: bool) -> Self {
        Value::Bool(v)
    }
}
impl From<i64> for Value {
    fn from(v: i64) -> Self {
        Value::Int(v)
    }
}
impl From<i32> for Value {
    fn from(v: i32) -> Self {
        Value::Int(v as i64)
    }
}
impl From<u32> for Value {
    fn from(v: u32) -> Self {
        Value::Int(v as i64)
    }
}
impl From<f64> for Value {
    fn from(v: f64) -> Self {
        Value::Float(v)
    }
}
impl From<&str> for Value {
    fn from(v: &str) -> Self {
        Value::String(v.to_string())
    }
}
impl From<String> for Value {
    fn from(v: String) -> Self {
        Value::String(v)
    }
}
impl From<Vec<u8>> for Value {
    fn from(v: Vec<u8>) -> Self {
        Value::Bytes(v)
    }
}

impl Value {
    /// An empty array, to [`pushed`](Self::pushed) into.
    pub fn array() -> Value {
        Value::Array(Vec::new())
    }

    /// An empty map, to [`with`](Self::with) into.
    pub fn map() -> Value {
        Value::Map(Vec::new())
    }

    /// Appends to an array (a `Nil` becomes an array first); any other kind is returned unchanged.
    pub fn pushed(mut self, item: impl Into<Value>) -> Value {
        if self == Value::Nil {
            self = Value::array();
        }
        if let Value::Array(items) = &mut self {
            items.push(item.into());
        }
        self
    }

    /// Sets `key` in a map (a `Nil` becomes a map first), replacing an existing key in place; any other kind is returned unchanged.
    pub fn with(mut self, key: &str, item: impl Into<Value>) -> Value {
        if self == Value::Nil {
            self = Value::map();
        }
        if let Value::Map(entries) = &mut self {
            let item = item.into();
            match entries.iter_mut().find(|(k, _)| k == key) {
                Some(entry) => entry.1 = item,
                None => entries.push((key.to_string(), item)),
            }
        }
        self
    }

    /// The value stored under `key` when this is a map that has it.
    pub fn get(&self, key: &str) -> Option<&Value> {
        match self {
            Value::Map(entries) => entries.iter().find(|(k, _)| k == key).map(|(_, v)| v),
            _ => None,
        }
    }

    /// A number as an `f64`: integers and floats both convert (the one conversion scripts expect). `None` for every other kind.
    pub fn as_f64(&self) -> Option<f64> {
        match self {
            Value::Float(f) => Some(*f),
            Value::Int(i) => Some(*i as f64),
            _ => None,
        }
    }

    /// True when `bytes` starts like an encoded Value (a plain text payload never can).
    pub fn looks_encoded(bytes: &[u8]) -> bool {
        bytes.first() == Some(&MAGIC[0])
    }

    /// The wire form, magic included.
    pub fn encode(&self) -> Result<Vec<u8>, ValueError> {
        let mut out = MAGIC.to_vec();
        encode_value(self, &mut out, 0)?;
        Ok(out)
    }

    /// Parses a whole message.
    pub fn decode(bytes: &[u8]) -> Result<Value, ValueError> {
        if bytes.len() < 4 || bytes[..3] != MAGIC[..3] {
            return err("not an encoded Value (bad magic)", 0);
        }
        if bytes[3] != MAGIC[3] {
            return err(&format!("unsupported Value wire version {}", bytes[3]), 3);
        }
        let mut reader = Reader { data: bytes, pos: 4 };
        let value = reader.value(0)?;
        if reader.pos != bytes.len() {
            return err("bytes follow the value", reader.pos);
        }
        Ok(value)
    }

    /// The text the cross-language test vectors use (see `Value.hpp`): two values are equal exactly when their text is.
    pub fn canonical_text(&self) -> String {
        let mut out = String::new();
        canonical_into(self, &mut out);
        out
    }
}

fn put_len(out: &mut Vec<u8>, n: usize) -> Result<(), ValueError> {
    let n = u32::try_from(n).map_err(|_| ValueError { message: "a length does not fit the 32-bit field of the wire format".into(), offset: out.len() })?;
    out.extend_from_slice(&n.to_le_bytes());
    Ok(())
}

fn encode_value(value: &Value, out: &mut Vec<u8>, depth: u32) -> Result<(), ValueError> {
    if depth > MAX_DEPTH {
        return err("value is nested deeper than MAX_DEPTH", out.len());
    }
    match value {
        Value::Nil => out.push(0),
        Value::Bool(b) => out.push(if *b { 2 } else { 1 }),
        Value::Int(i) => {
            out.push(3);
            out.extend_from_slice(&i.to_le_bytes());
        }
        Value::Float(f) => {
            out.push(4);
            out.extend_from_slice(&f.to_bits().to_le_bytes());
        }
        Value::String(s) => {
            out.push(5);
            put_len(out, s.len())?;
            out.extend_from_slice(s.as_bytes());
        }
        Value::Bytes(b) => {
            out.push(6);
            put_len(out, b.len())?;
            out.extend_from_slice(b);
        }
        Value::Array(items) => {
            out.push(7);
            put_len(out, items.len())?;
            for item in items {
                encode_value(item, out, depth + 1)?;
            }
        }
        Value::Map(entries) => {
            for (i, (key, _)) in entries.iter().enumerate() {
                if entries[..i].iter().any(|(k, _)| k == key) {
                    return err("a map has the key twice", out.len());
                }
            }
            out.push(8);
            put_len(out, entries.len())?;
            for (key, item) in entries {
                put_len(out, key.len())?;
                out.extend_from_slice(key.as_bytes());
                encode_value(item, out, depth + 1)?;
            }
        }
    }
    Ok(())
}

struct Reader<'a> {
    data: &'a [u8],
    pos: usize,
}

impl<'a> Reader<'a> {
    fn remaining(&self) -> usize {
        self.data.len() - self.pos
    }

    fn u32(&mut self, what: &str) -> Result<u32, ValueError> {
        if self.remaining() < 4 {
            return err(&format!("input ends inside {what}"), self.pos);
        }
        let v = u32::from_le_bytes(self.data[self.pos..self.pos + 4].try_into().unwrap());
        self.pos += 4;
        Ok(v)
    }

    fn u64(&mut self) -> Result<u64, ValueError> {
        if self.remaining() < 8 {
            return err("input ends inside a number", self.pos);
        }
        let v = u64::from_le_bytes(self.data[self.pos..self.pos + 8].try_into().unwrap());
        self.pos += 8;
        Ok(v)
    }

    fn take(&mut self, n: u32) -> Result<&'a [u8], ValueError> {
        if n as usize > self.remaining() {
            return err("a length runs past the end of the input", self.pos);
        }
        let s = &self.data[self.pos..self.pos + n as usize];
        self.pos += n as usize;
        Ok(s)
    }

    fn text(&mut self) -> Result<String, ValueError> {
        let n = self.u32("a length")?;
        let start = self.pos;
        let raw = self.take(n)?;
        match std::str::from_utf8(raw) {
            Ok(s) => Ok(s.to_string()),
            Err(_) => err("a string is not valid UTF-8", start),
        }
    }

    fn value(&mut self, depth: u32) -> Result<Value, ValueError> {
        if depth > MAX_DEPTH {
            return err("value is nested deeper than MAX_DEPTH", self.pos);
        }
        if self.remaining() < 1 {
            return err("input ends inside a value", self.pos);
        }
        let tag = self.data[self.pos];
        self.pos += 1;
        match tag {
            0 => Ok(Value::Nil),
            1 => Ok(Value::Bool(false)),
            2 => Ok(Value::Bool(true)),
            3 => Ok(Value::Int(self.u64()? as i64)),
            4 => Ok(Value::Float(f64::from_bits(self.u64()?))),
            5 => Ok(Value::String(self.text()?)),
            6 => {
                let n = self.u32("a length")?;
                Ok(Value::Bytes(self.take(n)?.to_vec()))
            }
            7 => {
                let n = self.u32("a length")?;
                if n as usize > self.remaining() {
                    return err("an array count is larger than the input that remains", self.pos);
                }
                let mut items = Vec::with_capacity(n as usize);
                for _ in 0..n {
                    items.push(self.value(depth + 1)?);
                }
                Ok(Value::Array(items))
            }
            8 => {
                let n = self.u32("a length")?;
                if (n as u64) * 5 > self.remaining() as u64 {
                    return err("a map count is larger than the input that remains", self.pos);
                }
                let mut entries: Vec<(String, Value)> = Vec::with_capacity(n as usize);
                for _ in 0..n {
                    let at = self.pos;
                    let key = self.text()?;
                    if entries.iter().any(|(k, _)| *k == key) {
                        return err("a map has the key twice", at);
                    }
                    let item = self.value(depth + 1)?;
                    entries.push((key, item));
                }
                Ok(Value::Map(entries))
            }
            _ => err(&format!("unknown value tag {tag}"), self.pos - 1),
        }
    }
}

fn hex(bytes: &[u8], out: &mut String) {
    for b in bytes {
        out.push_str(&format!("{b:02x}"));
    }
}

fn canonical_into(value: &Value, out: &mut String) {
    match value {
        Value::Nil => out.push_str("nil"),
        Value::Bool(b) => out.push_str(if *b { "true" } else { "false" }),
        Value::Int(i) => out.push_str(&format!("i:{i}")),
        Value::Float(f) => {
            out.push_str("f:");
            hex(&f.to_bits().to_be_bytes(), out);
        }
        Value::String(s) => {
            out.push_str("s:");
            hex(s.as_bytes(), out);
        }
        Value::Bytes(b) => {
            out.push_str("b:");
            hex(b, out);
        }
        Value::Array(items) => {
            out.push('[');
            for (i, item) in items.iter().enumerate() {
                if i > 0 {
                    out.push(',');
                }
                canonical_into(item, out);
            }
            out.push(']');
        }
        Value::Map(entries) => {
            out.push('{');
            for (i, (key, item)) in entries.iter().enumerate() {
                if i > 0 {
                    out.push(',');
                }
                hex(key.as_bytes(), out);
                out.push(':');
                canonical_into(item, out);
            }
            out.push('}');
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The shared vector list every language's codec is checked against.
    const VECTORS: &str = include_str!("../../../FFI/tests/bindings/value_vectors.txt");

    fn from_hex(s: &str) -> Vec<u8> {
        (0..s.len() / 2).map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap()).collect()
    }

    #[test]
    fn shared_vectors() {
        let (mut ok, mut bad) = (0, 0);
        for line in VECTORS.lines().filter(|l| !l.is_empty() && !l.starts_with('#')) {
            let parts: Vec<&str> = line.split(' ').collect();
            let bytes = from_hex(parts[2]);
            match parts[0] {
                "ok" => {
                    let value = Value::decode(&bytes).unwrap_or_else(|e| panic!("{}: should decode: {e}", parts[1]));
                    assert_eq!(value.canonical_text(), parts[3], "{}: canonical text", parts[1]);
                    assert_eq!(value.encode().unwrap(), bytes, "{}: re-encodes to the same bytes", parts[1]);
                    ok += 1;
                }
                "bad" => {
                    assert!(Value::decode(&bytes).is_err(), "{}: should be refused", parts[1]);
                    bad += 1;
                }
                other => panic!("unknown vector kind {other}"),
            }
        }
        assert!(ok >= 20 && bad >= 20, "the vector file has its cases ({ok} ok, {bad} bad)");
        println!("rust: {ok} ok vectors, {bad} bad vectors");
    }

    #[test]
    fn build_and_look_up() {
        let v = Value::map().with("name", "enemy.7").with("hp", 120).with("pos", Value::array().pushed(1.5).pushed(-2.0).pushed(0));
        assert_eq!(v.get("hp"), Some(&Value::Int(120)));
        assert_eq!(v.get("missing"), None);
        assert_eq!(v.get("hp").and_then(Value::as_f64), Some(120.0));
        assert_eq!(v.get("name").and_then(Value::as_f64), None);
        let bytes = v.encode().unwrap();
        assert!(Value::looks_encoded(&bytes) && !Value::looks_encoded(b"hello"));
        assert_eq!(Value::decode(&bytes).unwrap(), v);
        assert!(Value::Map(vec![("a".into(), Value::Nil), ("a".into(), Value::Nil)]).encode().is_err());
    }
}
