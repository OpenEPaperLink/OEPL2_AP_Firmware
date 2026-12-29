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

## Updates over the link

284 KB (H2) in about 5 s over USB; the AP reconnected about 3 s after the restart. A test image that never confirmed
itself ran its 120 s and rolled back by itself.
