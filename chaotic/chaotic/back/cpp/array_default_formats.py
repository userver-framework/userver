"""Translate built-in chaotic string formats to typed C++ values."""

import base64
import datetime
import re

from chaotic.back.cpp import types
from chaotic.front import types as front_types

_DATE = r'(-?[0-9]+)-([0-9]{1,2})-([0-9]{1,2})'
_TIME = r'T([0-9]{1,2}):([0-9]{1,2}):([0-9]{1,2})'
_SUFFIX = r'(?:\.([0-9]+))?(Z|z|[+-][0-9]{2}(?::?[0-9]{2}(?::?[0-9]{2})?)?)'
_EPOCH = datetime.date(1970, 1, 1)
_CLOCK = 'std::chrono::system_clock'


def _uuid(value: str) -> str:
    if value.startswith('{') and value.endswith('}'):
        value = value[1:-1]
    if not re.fullmatch(r'(?:[0-9a-f]{32}|[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12})', value, re.I | re.ASCII):
        raise ValueError('invalid UUID')
    octets = bytes.fromhex(value.replace('-', ''))
    return 'boost::uuids::uuid{{' + ', '.join(f'0x{byte:02x}' for byte in octets) + '}}'


def bytes_expr(data: bytes, cpp_type: str) -> str:
    # Escape every byte
    literal = ''.join(f'\\x{byte:02x}' for byte in data)
    return f'{cpp_type}{{"{literal}", {len(data)}}}'


def _base64(value: str) -> str:
    # Base64Decode ignores line breaks and accepts partially or fully omitted padding.
    value = value.replace('\n', '').replace('\r', '')
    data = value.rstrip('=')
    padding = -len(data) % 4
    if padding == 3 or len(value) - len(data) > padding:
        raise ValueError('invalid Base64 padding')
    binary = base64.b64decode(data + '=' * padding, validate=True)
    return f'::crypto::base64::String64{{{bytes_expr(binary, "std::string")}}}'


def _days(year: int, month: int, day: int) -> int:
    # The Gregorian calendar repeats exactly every 400 years. CCTZ also accepts
    # years outside the range 1..9999 of Python's datetime.date.
    cycles, remainder = divmod(year - 2000, 400)
    date = datetime.date(2000 + remainder, month, day)
    return (date - _EPOCH).days + cycles * 146097


def _offset(zone: str) -> int:
    if zone in ('Z', 'z'):
        return 0
    digits = zone[1:].replace(':', '').ljust(6, '0')
    hour, minute, second = (int(digits[i : i + 2]) for i in (0, 2, 4))
    if hour > 23 or minute > 59 or second > 59:
        raise ValueError('invalid UTC offset')
    seconds = hour * 3600 + minute * 60 + second
    return -seconds if zone.startswith('-') else seconds


def signed_literal(value: int) -> str:
    # The sign is a unary operator, so the positive magnitude must fit by itself.
    return '(-9223372036854775807 - 1)' if value == -(2**63) else str(value)


def _clock_time_point(ticks: int, unit: str) -> str:
    duration = f'std::chrono::{unit}{{{signed_literal(ticks)}}}'
    return f'{_CLOCK}::time_point{{std::chrono::floor<{_CLOCK}::duration>({duration})}}'


def _time_point(seconds: int, nanos: int) -> str:
    if not -(2**63) <= seconds < 2**63:
        raise ValueError('datetime out of range')
    # FromStringSaturating treats dates from year 10000 as infinity on every platform.
    if seconds >= 253402300800:
        return f'{_CLOCK}::time_point::max()'
    ticks = seconds * 10**9 + nanos
    if -(2**63) <= ticks < 2**63:
        return _clock_time_point(ticks, 'nanoseconds')
    limit = 'min' if ticks < 0 else 'max'
    saturated = f'{_CLOCK}::time_point::{limit}()'
    micros = ticks // 1000
    if not -(2**63) <= micros < 2**63:
        return saturated
    # libc++ can represent more dates with its microsecond clock than a nanosecond clock.
    return f"({_CLOCK}::period::den == 1'000'000 ? {_clock_time_point(micros, 'microseconds')} : {saturated})"


def _datetime(format_: front_types.StringFormat, cpp_type: str, value: str) -> str:
    # CCTZ parses the NUL-terminated input and allows surrounding ASCII whitespace.
    value = value.partition('\0')[0]
    text = value.strip(' \t\n\r\v\f')
    is_date = format_ == front_types.StringFormat.DATE
    match = re.fullmatch(_DATE if is_date else _DATE + _TIME + _SUFFIX, text)
    if not match:
        raise ValueError('invalid date or time')
    year, month, day = (int(part) for part in match.groups()[:3])
    if year == 0 and text.startswith('-'):
        raise ValueError('invalid year')
    days = _days(year, month, day)
    seconds = days * 86400
    if is_date:
        if -(2**63) <= seconds * 10**9 < 2**63:
            return f'{cpp_type}{{{cpp_type}::SysDays{{{cpp_type}::Days{{{days}}}}}}}'
        # DateFromRFC3339String casts the platform's saturated clock value back to days.
        return f'{cpp_type}{{std::chrono::time_point_cast<{cpp_type}::Days>({_time_point(seconds, 0)})}}'

    hour, minute, second = (int(part) for part in match.groups()[3:6])
    fraction, zone = match.groups()[6:]
    if hour > 23 or minute > 59 or second > 60:
        raise ValueError('invalid time of day')
    if format_ == front_types.StringFormat.DATE_TIME_ISO_BASIC and ':' in zone:
        raise ValueError('invalid basic UTC offset')
    seconds += hour * 3600 + minute * 60 + second - _offset(zone)
    # CCTZ normalizes leap seconds to the next minute and drops their fraction.
    nanos = int((fraction or '')[:9].ljust(9, '0')) if second != 60 else 0

    # The chaotic converters read the offset by replacing the first 19 characters
    # with the epoch, then parsing the remaining suffix with the format-specific %z.
    suffix = re.fullmatch(_SUFFIX, value[19:].rstrip(' \t\n\r\v\f'))
    if not suffix:
        raise ValueError('invalid datetime suffix')
    fraction, zone = suffix.groups()
    if format_ == front_types.StringFormat.DATE_TIME_FRACTION and fraction is None:
        raise ValueError('expected fractional seconds')
    if format_ != front_types.StringFormat.DATE_TIME and ':' in zone:
        raise ValueError('invalid basic UTC offset')
    return f'{cpp_type}{{{_time_point(seconds, nanos)}, std::chrono::seconds{{{_offset(zone)}}}}}'


def format_expr(schema: types.CppStringWithFormat, value: str, path: str) -> str:
    assert isinstance(schema.json_schema, front_types.String)
    format_ = schema.json_schema.format
    assert format_ is not None
    try:
        if format_ == front_types.StringFormat.UUID:
            return _uuid(value)
        if format_ == front_types.StringFormat.BYTE:
            return _base64(value)
        return _datetime(format_, schema.format_cpp_type.replace('userver::', 'USERVER_NAMESPACE::'), value)
    except ValueError as exc:
        raise ValueError(path, f'invalid {format_.name.lower().replace("_", "-")} default: {exc}') from None
