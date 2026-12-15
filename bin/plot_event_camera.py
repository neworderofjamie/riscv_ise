import numpy as np
events = np.fromfile("core_0_events.bin", dtype=np.uint16)

# Find timestep boundaries and split events
timesteps = np.where((events & (1 << 15)) != 0)[0]
event_timesteps = np.split(events, timesteps)[1:]

# Extract timestamps
event_timestamps = [e[0] & 32767 for e in event_timesteps]

# Remove these from events
event_timestamps = [int(e[0] & 32767) for e in event_timesteps]

event_frames = [np.bincount(e, minlength=1119) for e in event_timesteps]

event_frames = np.hstack(event_frames)
print(event_frames.shape)
