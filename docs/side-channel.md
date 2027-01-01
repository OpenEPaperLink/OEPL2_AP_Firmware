# The side channel: what an AP's own screen shows

An AP behind TCP (a radio whose UART a WiFi chip passes through to TCP port 6638) can have a screen of its own. The
coordinator tells it what to show over a *side channel*: plain text lines on TCP port **6639** of the same host.

It is separate from the coordinator link on purpose:
- **The link stays sealed and untouched.** The bridge passes port 6638 through byte for byte and can't read it.
- **The side channel carries no keys and no commands.** It only shows things, so it is plain text and needs no
  security. Anyone on the network can read what an AP shows on its screen anyway.
- **Anyone can implement it.** A bridge with a screen implements the "AP" end; a coordinator, or a script,
  implements the other end.

## Connecting

The coordinator connects to port 6639 of every AP it reaches over `socket://host:port`. The AP end greets first:

```
OEPL2-SIDE 1
```

An end that doesn't send this line within 5 seconds isn't a side channel: the coordinator closes the connection and
tries again after 5 minutes. One connection at a time: a new one replaces the old.

## Lines

UTF-8 text, one item per line, ending in `\n` (a `\r` before it is ignored). A line is a key, a space and a value
(the rest of the line, which may contain spaces). Lines are at most 200 bytes. **Unknown keys are ignored** at both
ends, so either side can add keys later without breaking the other.

### From the coordinator (every 10 seconds, and after a change)

| key | value | example |
|---|---|---|
| `name` | the AP's name | `name living room` |
| `status` | `online`, `no session`, `paused` or `radio off` | `status online` |
| `channel` | its radio channel | `channel 25` |
| `coordinator` | what is talking to it | `coordinator OEPL2 2.7.3` |
| `tags` | `<total> <online>`: starts a new tag list | `tags 12 11` |
| `tag` | `<mac> <status> <rssi> <name>`, at most 12; the ones to look at first come first (offline, late) | `tag 00000a1b2c3d4e5f online -58 kitchen` |
| `show` | the end of an update: draw it now | `show` |
| `ping` | the AP end answers `pong` | `ping` |

A tag's status is one of the coordinator's words: `online`, `late`, `offline`, `refreshing`, `transferring`,
`pairing`, `fault`. Its name may be empty.

### From the AP end (after the greeting, when something changes, and every 30 seconds)

| key | value | example |
|---|---|---|
| `device` | `<name> <firmware marker> <mac>` | `device OEPL2-AP-1A2B OEPL2-BRIDGE/s3/yellow/0001 AA:BB:CC:DD:1A:2B` |
| `wifi` | the network it is joined to | `wifi Home` |
| `ip` | its address (empty while not connected) | `ip 192.168.1.20` |
| `rssi` | its WiFi signal, in dBm | `rssi -61` |
| `hotspot` | its setup hotspot's name while that is on (empty otherwise) | `hotspot OEPL2-AP-1A2B` |
| `c6` | the radio: `<state> <version> <percent>`; state `running`, `starting`, `flashing`, `failed` or `unknown` | `c6 running 0311 0` |
| `link` | `<1 or 0> <peer>`: whether the coordinator link is connected, and from where | `link 1 192.168.1.5` |
| `uptime` | seconds since the bridge started | `uptime 3600` |
| `.` | the end of a group | `.` |

The coordinator shows these on the AP's card (WiFi, address, whether the screen is connected).

## Trying it by hand

```
$ nc 192.168.1.20 6639
OEPL2-SIDE 1
device OEPL2-AP-1A2B OEPL2-BRIDGE/s3/yellow/0001 AA:BB:CC:DD:1A:2B
wifi Home
...
.
name test
channel 11
tags 1 1
tag 00000a1b2c3d4e5f online -50 hello
show
```
