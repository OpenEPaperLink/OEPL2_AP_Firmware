# Measurements

What was measured while building the AP, and what was decided from it.

## Wi-Fi on the C6: dropped

The ESP32-C6 has one 2.4 GHz radio, shared by Wi-Fi and 802.15.4. Measured:

| Wi-Fi mode | coordinator link | 802.15.4 |
|---|---|---|
| power save on (modem sleep, the coexistence default) | about 113 ms round trip, occasional 20–30 s stalls | check-ins OK (reply 3 ms, about 10 % need a retry); image bursts lose about half their frames |
| power save off | 5–15 ms, stable | the AP is deaf: tags are not heard at all |
| 802.15.4 priority raised | Wi-Fi starved (over 1 s, drops) | check-ins 10/10 |

So the AP firmware has no Wi-Fi, and talks over USB or a UART. A network link belongs on a separate TCP-to-UART bridge.
Because the AP answers tags locally, link latency never reaches them.

## Pacing

A 9472-byte image, authenticated only, 121 parts, to a ZBS243 tag: gaps from 10 ms down to 0 all came in at the
minimum of 10–11 requests in about 2.3 s, with no loss even back to back. The tag's own block MAC (about 155 ms per KB)
sets the pace, not the radio. With ACKs and the 0.8 ms pause after an ACKed frame: about 0 retries.

## The chunk cache

Firmware for 5 tags at once (about 56 KB each, 4 different builds, 2 tags on a C6 and 3 on an H2): every block request
was served from the cache, with read-ahead keeping ahead even with three different images through the H2's 48 KB.
With three transfers on one channel, about 20 % of bursts lost a part to a neighbour's traffic and were asked for again:
a second or two, never a failure.

## The USB receive buffer (030A)

With 4 KB blocks on the H2, about 3 in 10 blocks stalled for about 245 ms. The cause: the USB serial driver drops data
that doesn't fit its receive buffer (2 KB then), and the link task can't drain it while a block burst holds the engine
lock. A lost chunk was asked for again only after 200 ms. Fix in 030A: 16 KB (C6) and 8 KB (H2) buffers, a `link_bad`
counter, asking again after 100 ms. Result: no stalls in 30 blocks on each chip, and the H2 went from about 10.5 to
15 KB/s.

030B tried asking for the next block before the burst instead of after it. That made the AP ask twice for chunks that
were waiting in the buffer (the burst lasts longer than the 100 ms), the H2's buffer overflowed again (`link_bad`
106), and the stalls came back. 030C went back to read-ahead after the burst.

The 100 ms was right for USB, but too short for a UART at 115200 baud, where one 1 KB chunk takes 90 ms. An EFR32MG21
behind a TCP bridge got 100 chunks for an image of 12, and the tag gave up on blocks that came too late. Since then the
AP doesn't ask again while chunks keep arriving, and waits 300 ms on a slow UART: 24 chunks for two images of 12.

## Updates over the link

284 KB (H2) in about 5 s over USB; the AP reconnected about 3 s after the restart. A test image that never confirmed
itself ran its 120 s and rolled back by itself.

## Moving the code to `core/` (030D against 030C)

In a live network, each with its own tag; raw images, encrypted, stored but not shown:

| | 030C | 030D |
|---|---|---|
| H2, 61440 bytes to a 7.5" 88MZ | 9.5 s, 76 requests | 10.3 s, 79 requests |
| C6, 153600 bytes to an 11.6" M3 | 10.1 s, 66 requests | 10.1 s, 70 requests |

One transfer each, so the H2's difference may be chance. No link errors on either. Answers to OEPL1 tags left after
about 2.1 ms on both.

## Measuring channels with tags attached

Four channels, at the slow pace that leaves room for the tags, took 200 to 206 s on the C6, H2 and MG21. Check-ins went
on meanwhile, and images arrived normally afterwards. Channel 20 was busy 0.3 % of the time at the C6 and 100 % at the
MG21 in the ZB-GW03, so that signal is local to the gateway.

## ACKs on the EFR32

RAIL doesn't recognise the ACK for a frame of ours in promiscuous mode, which the AP needs for roaming: every part to
a tag that sends ACKs went out four times. The AP now matches the ACK itself (type, sequence number) and waits 2 to
3 ms for it. An 11616-byte image from the MG21 to a ZBS243, one transfer each:

| | time | parts | retries | unacknowledged |
|---|---|---|---|---|
| before | 16.7 s | 148 | 444 | 148 |
| after | 8.7 s | 149 | 61 | 3 |

The tag's ACKs were complete 606 to 613 us after the end of the part. Of the attempts that failed, 53 got no ACK and 11
found the channel busy. An earlier transfer without the fix took 29.9 s.
