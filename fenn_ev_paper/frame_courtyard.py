import numpy as np

data = np.load("courtyard.npy")

# Only take on events
data = data[data["p"]]

# Get time in ms
t_ms = data["t"] // 1000

# Count events per ms
event_per_frame = np.bincount(t_ms)

# Take cumulative sum and use to split data
event_per_frame = np.cumsum(event_per_frame)
data = np.split(data, event_per_frame)

# Frame each split
frames = [np.bincount(d["x"].astype(np.uint32) + (d["y"].astype(np.uint32) * 320), minlength=(320*320)) for d in data]

# Stack frames
frames = np.vstack(frames)

# Clamp each pixel to 1 event per frame
frames = np.minimum(frames, 1)

# Pack and save
frames = np.packbits(frames, bitorder="little", axis=1)
frames.tofile("courtyard_bin_frames.bin")