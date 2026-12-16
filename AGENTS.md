# MappyHour

- Use portable C. Keep the machine clock, bus, cartridge, input, video and
  audio independent of wall time, UI and host adapters. Share the machine
  across native consumers and libretro.
- Keep firmware, cartridges, saves, machine paths, individual library
  inventories, logs and captures in ignored local or external storage. Use
  original redistributable fixtures and establish source and asset rights
  individually. Review staged material and package contents.
- Use the [maintainer workflow](docs/maintainer-workflow.md). If an authorized
  planning checkout is available, keep OpenGSD source commits disabled for
  planning and use its separate save command at workflow checkpoints.
- Run bounded tests in the background by default. Give refusals and the first
  guest stop path-free diagnostics. Distinguish guest progress, frame/PCM
  callbacks, actual frontend launch and observed play. Retain an authored
  positive control and a meaningful negative control.
- Use one canonical local gate in CI. Verify the actual installed package and
  record the tested revision, artifact digest, environment and scope.
