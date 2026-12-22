# Audio

The sound model turns completed writes to the command address into mono signed
16-bit samples at 48 kHz. It is a behavioral model, not a uPD1771C emulation:
the command shapes follow published hardware notes, and the pitch, timbre,
volume, mixing and silence choices are MappyHour's own. Every sample is a
function of the guest's absolute sample clock and the sample at which a command
completed; no wall time and no host enter. This page records the mappings, the
mix, the silence rules, what is accepted but silent, the private census, and how
far each statement is from the hardware.

## Behavioral claim

The audio is a behavioral model, not hardware-accurate. The pitch mapping
(`f = 24000 / (period + 1)` Hz), the eight authored 8-bit timbre masks, the
16-bit Galois LFSR with mask `B400h` and seed `ACE1h`, the 5-bit volume steps
and the 96-sample release ramp are all invented. The tables below record each
mapping in full; this block is the single pinned statement. The public tree
contains no known ROM-derived table, and the claim is exactly "no known
ROM-derived table".

**Grades.** The words are those of [the CPU notes](cpu.md#grades), plus one of
this page's own: `invented` is a MappyHour choice with no hardware claim, stated
exactly so tests can freeze it. Nothing here is hardware-verified. MAME marks
the SCV sound `MACHINE_IMPERFECT_SOUND`, so `emulator` means agreement with
MAME's model, not with the machine on the owner's desk.

## Registers

| Address | Use | Grade |
| --- | --- | --- |
| `3600h` | write-only command address; one command byte per write | assumed |

| Handshake rule | Grade |
| --- | --- |
| Every byte drops INT1; every byte but the last of a command raises it again | assumed |
| INT1 requests on its rising edge | datasheet |
| Port C bit 3 low holds the sound processor in reset | emulator |

| Command shape | Bytes | Grade |
| --- | --- | --- |
| `00h` | 1 | assumed |
| `01h` | 10: the command and nine payload bytes | assumed |
| `02h` | 4: the command, timbre, period and volume | assumed |
| `1Fh` | until `FEh 00h` | assumed |
| any other first byte | 1, counted as a whole command | assumed |

## Clock

| Field | Value or rule | Grade |
| --- | --- | --- |
| Guest state rate | 2,000,000 states per second | datasheet |
| Sample rate | 48,000 samples per second | invented |
| Sample index | `cycles / 125 * 3 + cycles % 125 * 3 / 125` | invented |
| Command onset | the sample at which the instruction writing the command's last byte completes | invented |
| Phase, level and LFSR state | functions of the absolute sample index and the command's origin, never of a count of rendered samples | invented |

## Channels

The `02h` tone is one channel.

| Byte | Field | Bits | Grade |
| --- | --- | --- | --- |
| 0 | `02h` | 7-0 | assumed |
| 1 | timbre selector | 7-5 | assumed |
| 1 | detune bits, ignored and deferred to AUDIO-09 | 4-0 | invented |
| 2 | period field | 7-0 | assumed |
| 3 | volume field | 4-0 | assumed |
| 3 | bits above the volume, ignored | 7-5 | invented |

| Rule | Value | Grade |
| --- | --- | --- |
| Half-period | `h = period + 1` samples | invented |
| Frequency | `f = 24000 / (period + 1)` Hz | invented |
| Full cycle | `2 * h` samples, divided into eight equal slots | invented |
| Slot selection | `slot = phase * 8 / (2 * h)`, bit 7 of the mask the first slot | invented |
| Sample | plus the level when the slot's mask bit is set, else minus the level | invented |
| Volume | 5-bit; level is `volume * 512` | invented |

The eight timbres are authored 8-bit masks, not sampled waveforms:

| Timbre | Duty | Mask | Grade |
| --- | --- | --- | --- |
| 0 | 1/2, the diagnostic square | `F0h` | invented |
| 1 | 1/8 | `80h` | invented |
| 2 | 1/4 | `C0h` | invented |
| 3 | 3/8 | `E0h` | invented |
| 4 | 5/8 | `F8h` | invented |
| 5 | 3/4 | `FCh` | invented |
| 6 | 7/8 | `FEh` | invented |
| 7 | two-pulse | `90h` | invented |

The `01h` noise command carries four (period, volume) pairs and one control
byte. `OPEN: variation 0/4 on enable bits and 3/4 on volume fields; the
assignment is not validated`. The four period fields varied 4/4; the
counts-only receipt is `census.json`.

| Byte | Field | Bits | Grade |
| --- | --- | --- | --- |
| 0 | `01h` | 7-0 | assumed |
| 1 | square 1 period | 7-0 | invented |
| 2 | square 1 volume | 4-0; 7-5 reserved | invented |
| 3 | square 2 period | 7-0 | invented |
| 4 | square 2 volume | 4-0; 7-5 reserved | invented |
| 5 | square 3 period | 7-0 | invented |
| 6 | square 3 volume | 4-0; 7-5 reserved | invented |
| 7 | noise period | 7-0 | invented |
| 8 | noise volume | 4-0; 7-5 reserved | invented |
| 9 | control: bits 0-3 enable squares 1-3 and noise, bits 4-5 noise clock select, bits 6-7 reserved | 7-0 | invented |

| Noise rule | Value | Grade |
| --- | --- | --- |
| Generator | 16-bit Galois LFSR, mask `B400h`, seed `ACE1h` | invented |
| Period | 65,535 states; the all-zero state never occurs | invented |
| Step rate | one step per `(period + 1) << select` samples | invented |
| Per-frame update | an `01h` update preserves phase; only an enabling from off resets it. A voice at volume 0 is treated as off, so a later update that enables or raises it attacks from phase 0 | invented |

## Mix

| Rule | Value | Grade |
| --- | --- | --- |
| Declared ceiling | 15,872, one bit below 2^14 | invented |
| Retail four-channel step | 128 per volume unit | invented |
| Retail tone step | 512 per volume unit | invented |
| Clamping | none; the ceiling holds by construction, because tone and noise are exclusive | invented |

The full-scale sums are exact: a tone at volume 31 is 15,872, and four noise
voices at volume 31 sum to `4 * 31 * 128 = 15,872`. No sample is clamped, so a
clamp path cannot hide an arithmetic defect.

## Silence

| Rule | Value | Grade |
| --- | --- | --- |
| No command playing | every sample is exactly 0 | invented |
| At load | every sample is exactly 0 until a command completes | invented |
| Attack | instantaneous: a tone or an enabling voice starts at its full level at the onset sample. A voice at volume 0 is treated as off, so raising it attacks from phase 0 | invented |
| Release | a 96-sample linear level ramp on off, volume change and PC3 release, then exact 0 | invented |
| Gain step bound | at most 168 per sample in the four-voice mix, 166 for the single tone | invented |
| Timbre or period change bound | the emitted sample changes by at most twice the channel level | invented |
| Absolute mean over one cycle | at most three quarters of the level when `2 * (period + 1)` is a multiple of eight; otherwise the eight slots are unequal and no bound beyond the level is claimed | invented |
| Frame-lag autocorrelation | at most 0.25 at lag 801 samples | invented |

## PCM

| Rule | Value | Grade |
| --- | --- | --- |
| `1Fh` command | accepted, acknowledged, counted and silent; no synthesis | invented |
| Terminator | `FEh 00h` | assumed |
| `pcm_unfinished` | counts commands abandoned by PC3 low | invented |

The counters satisfy two invariants:

```text
sound_bytes == sound_silence   * 1
             + sound_tone      * 4
             + sound_noise     * 10
             + pcm_bytes
             + sound_unknown   * 1
             + sound_abandoned * 1

pcm_commands == pcm_terminators + pcm_unfinished + pcm_open
```

The byte total assumes no unfinished non-PCM command at the end. A non-PCM
command abandoned mid-run by PC3 low is counted in `sound_abandoned`, so its
bytes stay in the total. The `01h` command is ten bytes, so its term is
`sound_noise * 10`.

## Census

The committed class counters are the census's only source. They are counts and
never print a byte, a path or a target name.

Over boot plus 3,940 scripted frames, the public census counts 42,876 sound
bytes: 34 silence commands, 823 tone commands, 3,955 noise commands,
0 `1Fh` PCM commands and 0 unknown commands, with 38,065 acknowledges. `1Fh`
PCM is accepted, acknowledged and counted but not synthesized. No cartridge
name and no byte value other than the documented `1Fh` is published here.

| Counter | Meaning | Grade |
| --- | --- | --- |
| `sound_bytes` | bytes written to `3600h` | invented |
| `sound_unknown` | of those, unknown first bytes of a command | invented |
| `sound_unknown_byte` | the first byte of the first unknown command; 0 until one | invented |
| `sound_abandoned` | bytes of a non-PCM command abandoned by PC3 low before it completed | invented |
| `sound_silence` | completed `00h` commands | invented |
| `sound_tone` | completed `02h` commands | invented |
| `sound_noise` | completed `01h` commands | invented |
| `sound_pcm` | completed `1Fh` commands | invented |
| `pcm_bytes` | every byte of every `1Fh` command | invented |
| `pcm_commands` | `1Fh` commands started | invented |
| `pcm_terminators` | `1Fh` commands that saw `FEh 00h` | invented |
| `pcm_unfinished` | `1Fh` commands abandoned by PC3 low | invented |
| `pcm_open` | the runner's report of a `1Fh` command still open at the end of a run | invented |
| `sound_acks` | acknowledges delivered on INT1 | invented |

The private receipt is counts-only, with `schema_version: 1`, a fixed key set,
`revision` and `tool_version`, and no wall-clock date, so the same inputs give
the same receipt. It is written under `.local/receipt/census.json`; the private
tool prints one fixed line and no path.

## Grades

| Grade | Source |
| --- | --- |
| `datasheet` | an NEC data sheet; no uPD1771C data sheet was available, so no sound field carries it except the sibling CPU's INT1 edge |
| `sibling` | the uPD7801 CPU notes in [cpu.md](cpu.md), for the CPU-side INT1 edge and PC3 control |
| `emulator` | the pinned MAME driver and core, facts only; MAME marks SCV sound `MACHINE_IMPERFECT_SOUND` |
| `assumed` | Takeda's provisional analysis or another hobby source; no authoritative source |
| `invented` | a MappyHour choice with no hardware claim, stated exactly so tests can freeze it |

### Provenance review

- The public tree contains no table copied from the uPD1771C mask ROM, MAME's
  removed HLE `WAVEFORMS[8][32]`, eSCV's `timbre_table[8][256]`, Furnace, or a
  hardware capture. The eight timbres are authored 8-bit masks, not sampled
  waveforms.
- The LFSR is a generic 16-bit maximal-length LFSR with a published polynomial,
  not the chip's PRNG.
- `tools/check-provenance.py` refuses the known table shapes; it cannot prove
  the absence of every possible derivation. The claim is exactly "no known ROM-derived table",
  and the remainder is a documented review.

### What this does not show

- It is not evidence about a real console. The pitch mapping, the eight
  timbres, the volume steps, the ceiling, the ramp and the LFSR are invented;
  the owner's ear check is recorded by the fixed-word Deck receipt, not claimed
  on this page.
- It does not synthesize `1Fh` PCM; the command is accepted and counted, and
  the silence is a documented limitation, not a measurement.
- It does not reproduce the hardware's timbre or noise sequence; the model is
  audibly its own, and exact matching is AUDIO-09.
