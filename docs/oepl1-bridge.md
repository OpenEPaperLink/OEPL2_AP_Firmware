# The OEPL1 bridge in the AP

`main/oepl1.c` lets an OEPL2 AP see tags that run the original OpenEPaperLink (OEPL1) firmware, and move them to OEPL2
with an OEPL1 firmware update. The protocol side is in
[OEPL2_Protocol spec/13](https://github.com/OpenEPaperLink/OEPL2_Protocol/blob/main/spec/13-oepl1-bridge.md).

## Kept apart

- Kconfig `OEPL2_OEPL1` (on by default). The firmware builds without it; the engine calls the bridge through three
  hooks (frames on the OEPL1 PAN, link messages 31–33, and an idle hook for bursts).
- Its own task (`oepl1`) sends block bursts, one part per engine-lock round, so OEPL2 tags are still answered in
  between. One transfer at a time, as an OEPL1 AP does.

## What it does

- **Off (mode 0):** listens on PAN `0x4447` and reports OEPL1 pings and check-ins to the coordinator (EV_OEPL1), at most
  once per tag per 10 s (check-ins) or 60 s (pings).
- **On (mode 1):** answers pings (PONG) and check-ins ("no data, check in again in N minutes"), so tags that lost their
  OEPL1 AP associate.
- **A migration:** offers the image the coordinator named (OEPL1_OFFER) in the reply to the tag's next check-in, then
  serves 4 KB blocks: a cached block 20 ms after the BlockRequestAck (pleaseWait 15 ms), a missing one after fetching
  it from the coordinator (pleaseWait 140 ms), and the next block fetched ahead.

## The ZBS243 ACK wait

OEPL1 tags ask for an ACK on their pings and check-ins. After sending, a ZBS243 waits out the ACK time and only then
really listens; a frame that starts arriving before that is lost. The first version sent PONGs about 0.4 ms after the
ping, and none reached a ZBS243 (80 answered pings, no association), while Telink-based tags associated at once. Since
then every reply to an ACK-requesting OEPL1 frame is held until 0.95 ms after reception and sent without CCA; a ZBS243
then took the first PONG, at about 2.1 ms.

## Measured

A 2.7" UC tag flashed with OEPL1 002A associated, sent a full check-in, was migrated, and was back on OEPL2 37 s after
"migrate": 14 blocks (56 KB, 588 parts) in 14 s.
