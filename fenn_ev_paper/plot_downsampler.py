import matplotlib.pyplot as plt
import numpy as np
import seaborn as sns
import plot_settings

from itertools import product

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


# Load chosen frames
frame_indices = [32, 32, 40, 25,
                 25, 17, 29, 25]
frames = []
for (r, p), f in zip(product([64, 128], ["", "_on", "_off", "_merge"]), frame_indices):
    if p == "_merge":
        res = (r, r)
        offset = (r * r) // 2
    else:
        res = (r, r, 2)
        offset = r * r

    frames.append((load_and_frame(f"core_0_events_{r}_{r}{p}.bin", res)[f], 
                   load_and_frame(f"core_1_events_{r}_{r}{p}.bin", res, offset)[f]))

fig, axes = plt.subplots(2, 4, figsize=(plot_settings.column_width, 2))

cmap = sns.color_palette("vlag", as_cmap=True)
for i, (a, f) in enumerate(zip(axes.flatten(), frames)):
    a.imshow(f[0] + f[1], aspect=1.0, vmin=-10, vmax=10, 
             cmap=cmap, rasterized=True)
    # Loop through image axes
    
    sns.despine(ax=a)
    a.xaxis.grid(False)
    a.yaxis.grid
    a.set_xticks([])
    a.set_yticks([])

axes[0,0].set_ylabel("64x64")
axes[1,0].set_ylabel("128x128")
    
axes[1,0].set_xlabel("Both")
axes[1,1].set_xlabel("On-only")
axes[1,2].set_xlabel("Off-only")
axes[1,3].set_xlabel("Merged")

fig.tight_layout(pad=0)

if not plot_settings.presentation:
    fig.savefig("downsampler.pdf", dpi=600)
plt.show()
