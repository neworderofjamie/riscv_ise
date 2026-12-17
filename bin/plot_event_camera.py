import numpy as np
import matplotlib.pyplot as plt
import sys

TIME_BIN_MS = 100

def load_and_frame(filename, resolution, offset=0):
    events = np.fromfile(filename, dtype=np.uint16)

    # Find timestep boundaries and split events
    timesteps = np.where((events & (1 << 15)) != 0)[0]
    event_timesteps = np.split(events, timesteps)[1:]

    # Extract timestamps
    event_timestamps = [int(e[0] & 32767) for e in event_timesteps]
    print(f"Last timestamp: {event_timestamps[-1]}")

    # Remove these from events and apply offset
    event_timesteps = [e[1:] + offset for e in event_timesteps]
    
    counts = [len(e) for e in event_timesteps]
    print(f"{len(event_timesteps)} timesteps recorded")
    print(f"Events per-timestep: min={np.amin(counts)}, max={np.amax(counts)}, average={np.mean(counts)}")
    
    # Frame
    num_pixels = np.prod(resolution)
    event_frames = [np.bincount(e, minlength=num_pixels) for e in event_timesteps]

    # Chop off end to make multiple of time bins
    num_time_bins = len(event_frames) // TIME_BIN_MS
    event_frames = event_frames[:TIME_BIN_MS * num_time_bins]

    # Stack frames and reshape
    event_frames = np.vstack(event_frames)
    event_frames = np.reshape(event_frames, (num_time_bins, TIME_BIN_MS) + resolution)
    
    # Sum over bins
    event_time_bins = np.sum(event_frames, axis=1)
    
    # Swap X and Y
    event_time_bins = np.swapaxes(event_time_bins, 1, 2)

    # If there is a polarity component, subtract polarities and return
    if len(event_time_bins.shape) == 4:
        return event_time_bins[:,:,:,1] - event_time_bins[:,:,:,0]
    # Otherewise, return directly
    else:
        return event_time_bins


dimension = int(sys.argv[3])
resolution = (dimension, dimension, 2)

core_0_frame = load_and_frame(sys.argv[1], resolution )
core_1_frame = load_and_frame(sys.argv[2], resolution, dimension * dimension)

fig, axes = plt.subplots(7, 7, sharex="col", sharey="row")

for i, (a, c0, c1) in enumerate(zip(axes.flatten(), core_0_frame, core_1_frame)):
    a.set_title(f"Time bin {i}")
    a.imshow(c0 + c1, aspect=1.0, vmin=-10, vmax=10, cmap="jet")

plt.show()
