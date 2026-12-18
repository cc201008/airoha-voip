# Hardware adaptation notes

This note collects reusable lessons from supporting the AN758x voice
platform and SLIC variants.  It is not a chronological changelog.  Current
interfaces are described in `docs/architecture.md` and
`docs/asterisk-sip.md`; recurring failure modes are in `docs/pitfalls.md`.

## Recommended bring-up order

For a new SoC or board variant, validate one layer at a time:

1. **Driver generation**: confirm the SoC generation and use matching PCM,
   transport and SLIC drivers.  Do not force a driver written for another
   generation onto a new SoC.
2. **Transport**: verify control-register/ID reads and repeated reads.
   Treat `0xffff` or drifting values as transport/clock problems, not as a
   SLIC fault.
3. **PCM**: enable the PCM clock, verify loopback, then check frame timing
   (8 kHz, 16-bit, 10 ms frames) and DMA descriptor completion.
4. **SLIC**: load the line/ring configuration, run reset and initialization,
   then verify each state transition (disconnect, standby, active, ring)
   independently before enabling audio.
5. **Userspace**: validate tone playback and echo through the PCM device,
   then bring up the Asterisk channel, SIP registration and dial plan.

Write down the result of each layer on the actual board; a later layer
failing is usually caused by an earlier layer being only partially valid.

## Reusable constraints

### PCM and DMA

- Keep TX and RX descriptor rings separate and aligned; do not place one
  ring directly after the other if the hardware requires separate bases.
- Re-arming descriptors must preserve status bits owned by the hardware.
- A descriptor error interrupt should disable the engine, record the error
  and restart the stream cleanly.
- Keep enough TX silence prefill to cover userspace scheduling latency.
- Prefer the descriptor interrupt for streaming.  A high-resolution
  polling thread is a fallback for platforms without a usable IRQ.
- Validate channel-to-slot mapping on the board; do not assume a single
  enabled slot behaves like the full slot table without testing DMA.

### Transport (ZSI/CSI)

- Treat ZSI and CSI as transport layers; PCM clock, slot and DMA setup
  belong to the PCM driver.
- Keep resets scoped to the transport block.  Do not pulse PCM block reset
  bits while the PCM clock is in use.
- Verify clock gates, pinmux and reset dependencies.  A correct transport
  handshake still reads invalid data if the PCM clock is not running.
- Serialize transport transactions and keep a complete transaction
  atomic with respect to interrupts; preemption mid-frame can corrupt the
  bus state and audio.
- Follow the interface framing and timing requirements exactly.  Partial
  frame reads can desynchronize the wrapper even when the first read
  appears to succeed.

### SLIC initialization and state

- Profile choice and state-transition order are hardware-specific.  Verify
  the actual state readback after each step rather than assuming a write
  took effect.
- Calibration or power-up notifications may be asynchronous.  Wait for
  the completion indication before requesting the next operating state.
- Hook and ring transitions need explicit cleanup: an off-hook during
  ringing must cancel ringing, and stopping ring must restore the proper
  idle/off-hook state.
- Use hardware DTMF events when the SLIC provides them; only run an
  in-band detector on backends without that capability.
- Line echo cancellation and handset sidetone are different problems;
  do not diagnose acoustic coupling as a hybrid echo failure.

### Board integration

- Device creation may happen after a long firmware/configuration load.
  Userspace setup should wait for the device before changing ownership or
  starting services.
- Prefer an interrupt-driven firmware event path when the board provides
  it, with polling as a verified fallback for variants without that
  wiring.
- Record the validated board variants explicitly.  On this platform the
  HG5582A and XG-140G MF are validated; XG-140G MD/TF use the same driver
  path but remain untested.
