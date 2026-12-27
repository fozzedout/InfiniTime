# Health Log Service

## Introduction

The health log service exposes the watch's heart rate + step backlog to a companion
application. Records are collected in RAM every 10 minutes, written to the external flash
while the screen is off (or after one interval), and drained on demand over BLE.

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

Each record is 7 bytes:

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 4 | Epoch UTC (seconds) |
| 4 | 1 | Heart rate in bpm (0 = no reading) |
| 5 | 2 | Steps since the previous record |

The page size is `8 + 7 * count`, capped by `MTU - 3`. A page can hold at most 35
records; the phone's ATT MTU must leave at least 15 payload bytes or no page is built.

## Drain sequence

1. Connect, enable notifications on the Data characteristic (`00060001`), and request a
   larger ATT MTU. Subscribing does not start sending: a bonded phone's CCCD may be
   restored before its application listens. Request the MTU before writing `0x01` so the
   first page is built for the negotiated payload.
2. Write `0x01` to the Control characteristic.
3. Receive a Data notification.
4. Store the records (idempotently), keyed by each record's epoch. Records carry no
   sequence number; the token is a delivery cursor only.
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
- `steps` is the step delta since the previous record.
- `bpm == 0` means no reading was available (HR off, not worn, or no lock).
- `epoch` is UTC; records logged while the clock was unset are back-dated at flush time
  once the time has been valid for 30 seconds.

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
phone may already have stored from that live count. For each record the phone stores
`max(0, steps - steps already stored in (previous record epoch, epoch])`, where `steps` is
the record's step delta. Drain the backlog before subscribing to the live step count;
otherwise the first live total is booked as one lump at reconnect time.

The live heart rate characteristic is also unchanged, so while connected the same reading
arrives twice (live and in the health-log record). The phone must store it once: it drops
the record's `bpm` when a live reading with that `bpm` is already stored for the interval.

## What a reboot loses

A reset loses the open interval and any records still in RAM. Normally only the open
interval is lost; if the screen is held on, up to one more closed record may still be
waiting in RAM.

## Storage and retention

Records live in `/hrlog/` as segment files named with 8 lowercase hex digits (the
sequence number of the first record). Each segment holds up to 512 records of 8 bytes
(`epoch u32`, `bpm u8`, `steps u16`, CRC-8 with poly `0x07`/init `0xFF`), one 4096-byte
flash block. `/hrlog/ack` holds a `u32` token + CRC-8 (5 bytes): everything below that
sequence number was acknowledged.

4032 records x 8 bytes = 32 KiB is guaranteed. Up to 9 segments (36 KiB maximum on flash,
one spare segment) are kept. When a new segment is needed and 9 already exist, the oldest
is dropped.
A corrupt record is skipped and covered by the token; an invalid epoch (`0` or
`0xFFFFFFFF`) or bad CRC marks a record corrupt. Format changes must use a new directory
name so old data is not misread.
