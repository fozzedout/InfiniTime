# Health Log Service

## Introduction

The health log service exposes the watch's heart rate + step backlog to a companion
application. Records are collected in RAM every 10 minutes, written to the external flash
while the screen is off (or after one interval), and drained on demand over BLE. On every
boot the son build also appends one boot row recording why the watch reset, which commit
is running and whether the image is validated.

The service is only available in the **son** build (`INFINITIME_SON_BUILD`).

## Service

The service UUID is **00060000-78fc-48fe-8e23-433b3a1942d0**.

## Characteristics

### Data (UUID 00060001-78fc-48fe-8e23-433b3a1942d0)

NOTIFY only. Pages are pushed on this characteristic.

### Control (UUID 00060002-78fc-48fe-8e23-433b3a1942d0)

WRITE only. Commands are:

| Byte 0 | Length | Meaning |
| --- | --- | --- |
| `0x01` | 1 | Request a page (also starts streaming new records) |
| `0x02` | 5 | Acknowledge a token: `0x02` + `u32` little-endian token |

Anything else returns `BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN` (bad length) or
`BLE_ATT_ERR_UNLIKELY` (unknown opcode).

## Packet formats

### Data page

All multi-byte values are little-endian.

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 1 | Type = `0x01` |
| 1 | 1 | Record count (0..35) |
| 2 | 4 | Token: sequence number after the last record covered |
| 6 | 2 | Remaining sequence numbers after this token (saturated at 65535) |
| 8 | count * 7 | Records |

Each record is 7 bytes. A record is either a sample or a boot row, distinguished by bit 31
of the leading `u32` (a sample's epoch UTC stays below 2^31 until 2038).

Sample record (bit 31 clear):

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 4 | Epoch UTC (seconds) |
| 4 | 1 | Heart rate in bpm (0 = no reading) |
| 5 | 2 | Steps since the previous sample |

Boot row (bit 31 set):

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 4 | Tag word: bit 31 = 1, bits 30..29 = 0, bit 28 = image validated, bits 27..24 = reset reason, bits 23..0 = first 6 hex digits of the git commit hash |
| 4 | 3 | Low 24 bits of the boot's epoch UTC, little-endian |

The page size is `8 + 7 * count`, capped by `MTU - 3`. A page can hold at most 35
records; the phone's ATT MTU must leave at least 15 payload bytes or no page is built.

## Boot rows

A boot row uses the same 8-byte flash record and CRC as a sample, so storage, paging and
drain are unchanged; its CRC byte is dropped from the 7-byte page record like any other.
The tag word is little-endian, for example `0x92d56dcb` means validated, `SoftReset`,
commit `d56dcb`. Bits 30..29 are zero, and if the commit hash is short, empty or not hex
the missing/remaining digits are zero.

Reset reason values:

| Value | Reason |
| --- | --- |
| 0 | ResetPin |
| 1 | Watchdog |
| 2 | SoftReset |
| 3 | CpuLockup |
| 4 | SystemOff |
| 5 | LpComp |
| 6 | DebugInterface |
| 7 | NFC |
| 8 | HardReset |

`Watchdog` also covers a button held down for 7 s or more, because the watchdog is not
reloaded while the button is down.

The stored time is only the low 24 bits of the boot epoch UTC in seconds, so it wraps every
194 days. To recover the full time, take the latest time not after the receive time (with a
small allowance for clock differences) whose low 24 bits match the stored value.

A boot row is **not a sample**. A reader must test bit 31 before using the remaining bytes
as bpm/steps, must not store a boot row as heart rate or steps, and must not use one as the
"previous record" when reconciling steps.

The row is written by the firmware that runs **after** the reset. If the bootloader reverts
to an older image without boot rows, nothing is recorded.

## Drain sequence

1. Connect, enable notifications on the Data characteristic (`00060001`), and request a
   larger ATT MTU. Subscribing does not start sending: a bonded phone's CCCD may be
   restored before its application listens. Request the MTU before writing `0x01` so the
   first page is built for the negotiated payload.
2. Write `0x01` to the Control characteristic.
3. Receive a Data notification.
4. Store the sample records (bit 31 clear) idempotently, keyed by each sample's epoch.
   Handle boot rows separately: they are not samples and carry a 24-bit time, not an
   epoch. Records carry no sequence number; the token is a delivery cursor only.
5. Ack the page with `0x02` + the page's token only if `count > 0`.
6. Repeat from step 3 while `remaining != 0`; each accepted ack produces the next page
   when records remain.
7. After the backlog is drained, new records are pushed as they are logged while
   streaming remains active.

A page with `count == 0` and `remaining > 0` means the records could not be read from
flash. Do not ack it; request a page again later. Ack only pages with `count > 0`.

When the subscription ends (or the connection terminates), streaming stops; records are
redelivered from the last acknowledged sequence after reconnect.

## Rules

- Records are deleted only after an ack has been accepted and the ack file written.
- Delivery is **at-least-once**: reconnecting or rebooting may redeliver unacknowledged
  records, so the phone must be idempotent.
- Tokens are opaque sequence numbers; an ack is accepted only when it is greater than the
  persisted/running acked sequence and no greater than what was sent.
- For sample records, `steps` is the step delta since the previous sample.
- For sample records, `bpm == 0` means no reading was available (HR off, not worn, or no lock).
- `epoch` is UTC; sample records logged while the clock was unset are back-dated at flush
  time once the time has been valid for 30 seconds. A boot row's time is back-dated the
  same way before its low 24 bits are stored.
- Boot rows are never dropped when the pending queue overflows: the oldest sample is
  dropped and its steps are merged into the next sample instead.

## Recording intervals

There is one fixed interval of 10 minutes holding all readings. It closes:

- on a successful background heart-rate result, always, so the record's epoch is the
  time of the reading;
- on a failed background result, when that result arrives at least 60 s after the previous
  record;
- at 600 s with the median of the 20 s slots of foreground readings (each slot holds its
  last reading);
- at 660 s with `bpm = 0`, when there was no background result and no foreground reading
  (steps are still recorded).

With the screen on and heart rate running continuously this gives 6 records/h. The
worst mix of background and foreground closes is under 12 records/h (background results
and 600 s closes are each at least 600 s apart).

## Steps reconciliation

The live step count characteristic is unchanged, so health-log records cover steps the
phone may already have stored from that live count. For each sample record (bit 31 clear)
the phone stores `max(0, steps - steps already stored in (previous sample epoch, epoch])`,
where `steps` is the sample's step delta. Skip boot rows when finding the previous record:
a boot row must not be used as the "previous record". Drain the backlog before subscribing
to the live step count; otherwise the first live total is booked as one lump at reconnect
time.

The live heart rate characteristic is also unchanged, so while connected the same reading
arrives twice (live and in the health-log record). The phone must store it once: it drops
the record's `bpm` when a live reading with that `bpm` is already stored for the interval.

## What a reboot loses

A reset loses the open interval and any sample records still in RAM. Normally only the
open interval is lost; if the screen is held on, up to one more closed sample may still be
waiting in RAM. The firmware that starts after the reset appends one boot row for the new
boot; if the bootloader reverts to an older image without boot rows, nothing is recorded.

## Storage and retention

Records live in `/hrlog/` as segment files named with 8 lowercase hex digits (the
sequence number of the first record). Each segment holds up to 512 records of 8 bytes, one
4096-byte flash block. A sample record is `epoch u32`, `bpm u8`, `steps u16`, CRC-8; a
boot row is `tag u32`, `low 24 bits of epoch u24`, CRC-8 (poly `0x07`/init `0xFF` over
bytes 0..6). Boot rows extend the format compatibly using the same directory name: older
firmware passes them through as ordinary records. `/hrlog/ack` holds a `u32` token +
CRC-8 (5 bytes): everything below that sequence number was acknowledged.

4032 records x 8 bytes = 32 KiB is guaranteed. Up to 9 segments (36 KiB maximum on flash,
one spare segment) are kept. When a new segment is needed and 9 already exist, the oldest
is dropped.
A corrupt record is skipped and covered by the token; a leading `u32` of `0` or
`0xFFFFFFFF` or a bad CRC marks a record corrupt. Other format changes must use a new
directory name so old data is not misread.
