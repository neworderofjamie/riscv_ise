import cv2
import numpy as np
import pyfenn.fenn_backend as backend

from argparse import ArgumentParser
from enum import IntEnum
from pyfenn.models import SparseLinear, Memset
from pyfenn.utils import PythonLogAppender

from pyfenn.utils import (build_sparse_connectivity, build_spike_array, ceil_divide,
                          copy_and_push, generate_one_to_one, get_views, 
                          pull_spikes, split_sparse_connectivity, zero_and_push)

# Enumeration of the detectors in the output layer of model
class Detector(IntEnum):
    LEFT = 0
    RIGHT = 1
    UP = 2
    DOWN = 3

# Standard CUBA LIF model with single synaptic time constant
class CUBALIF:
    def __init__(self, backend, shape, tau_m: float, tau_syn: float,
                 v_thresh: float, name: str = ""):
        self.shape = shape
        dtype = "s5_10_sat_t"

        syn_scale = tau_syn * (1.0 - np.exp(-1.0 / tau_syn))
        beta = np.exp(-1.0 / tau_syn)
        alpha = np.exp(-1.0 / tau_m)

        self.v = backend.Variable(self.shape, dtype, name=f"{name}_V")
        self.i = backend.Variable(self.shape, "s6_9_sat_t", name=f"{name}_I")
        channel = backend.EventChannel(self.shape, name=f"{name}_out_spikes")
        self.spike_sink = channel.sink
        self.out_spikes = channel.source
        self.process = backend.NeuronUpdateProcess(
            f"""
            s5_10_sat_t inSyn;
            {{
                inSyn = (I @ {syn_scale}h10);
                I *= {beta}h15;
            }}
            
            // Update V
            const s5_10_sat_t VAlpha = {tau_m / 1.0}h10 * inSyn;
            V = VAlpha - ({alpha}h15 * (VAlpha - V));
            
            if(V >= {float(v_thresh)}h10) {{
               Spike();
               V = 0.0h10;
            }}
            """,
            {"V": self.v, "I": self.i},
            {"Spike": self.spike_sink},
            name=name)


# Standard CUBA LIF model with seperate inhibitory and excitatory synaptic time constants
class CUBALIFIE:
    def __init__(self, backend, shape, tau_m: float, tau_syn_exc: float, tau_syn_inh, 
                 v_thresh: float, num_timesteps: int = 1, name: str = ""):
        self.shape = shape
        dtype = "s5_10_sat_t"

        exc_scale = tau_syn_exc * (1.0 - np.exp(-1.0 / tau_syn_exc))
        inh_scale = tau_syn_inh * (1.0 - np.exp(-1.0 / tau_syn_inh))
        beta_exc = np.exp(-1.0 / tau_syn_exc)
        beta_inh = np.exp(-1.0 / tau_syn_inh)
        alpha = np.exp(-1.0 / tau_m)

        self.v = backend.Variable(self.shape, dtype, name=f"{name}_V")
        self.i_exc = backend.Variable(self.shape, "s10_5_sat_t", name=f"{name}_IExc")
        self.i_inh = backend.Variable(self.shape, "s10_5_sat_t", name=f"{name}_IInh")
        self.spike_sink = backend.EventSinkBuffer((num_timesteps + 1,) + self.shape, 
                                                  name=f"{name}_spike_sink")
        self.process = backend.NeuronUpdateProcess(
            f"""
            s5_10_sat_t inSyn;
            // Excitatory
            {{
                inSyn = (IExc @ {exc_scale}h10);
                IExc *= {beta_exc}h15;
            }}
            
            // Inhibitory
            {{
                inSyn += (IInh @ {inh_scale}h10);
                IInh *= {beta_inh}h15;
            }}
            
            // Update voltage
            const s5_10_sat_t VAlpha = {tau_m / 1.0}h10 * inSyn;
            V = VAlpha - ({alpha}h15 * (VAlpha - V));
            
            if(V >= {float(v_thresh)}h10) {{
               Spike();
               V = 0.0h10;
            }}
            """,
            {"V": self.v, "IExc": self.i_exc, "IInh": self.i_inh},
            {"Spike": backend.SlicedEventSink(self.spike_sink, True)},
            name=name)

# Size of (square) camera input 
INPUT_SIZE = 320

# Size of (square) downsampling kernel
KERNEL_SIZE = 8

# Size of (square) macro-pixel layer
MACRO_PIXEL_SIZE = INPUT_SIZE // KERNEL_SIZE

# Size of (square) detector layer 
DETECTOR_SIZE = MACRO_PIXEL_SIZE - 2

INPUT_MACRO_PIXEL_WEIGHT_FRACTIONAL_BITS = 9
INPUT_MACRO_PIXEL_WEIGHT = int(round(0.8 / 2.56 * 2**INPUT_MACRO_PIXEL_WEIGHT_FRACTIONAL_BITS))

MACRO_PIXEL_DETECTOR_WEIGHT_FRACTIONAL_BITS = 5
MACRO_PIXEL_DETECTOR_EXC_WEIGHT = int(round(1.0 * 2**MACRO_PIXEL_DETECTOR_WEIGHT_FRACTIONAL_BITS))
MACRO_PIXEL_DETECTOR_INH_WEIGHT = int(round(-0.5 * 2**MACRO_PIXEL_DETECTOR_WEIGHT_FRACTIONAL_BITS))

# Number of timesteps to run between updating visualisation
NUM_TIMESTEPS_PER_FRAME = 33

NUM_MACRO_PIXELS = MACRO_PIXEL_SIZE * MACRO_PIXEL_SIZE
NUM_DETECTORS = DETECTOR_SIZE * DETECTOR_SIZE * len(Detector)

OUTPUT_SCALE = 12
FLOW_PERSISTENCE = 0.995**NUM_TIMESTEPS_PER_FRAME
OUTPUT_VECTOR_SCALE = 2.0

# Loop through macro pixels
macro_pixel_detector_exc_conn = []
for yi in range(MACRO_PIXEL_SIZE):
    for xi in range(MACRO_PIXEL_SIZE):
        row_inds = []

        # If we're not in the border of the macro pixel layer
        if xi >= 1 and xi < (MACRO_PIXEL_SIZE - 1) and yi >= 1 and yi < (MACRO_PIXEL_SIZE - 1):
            xj = (xi - 1) * len(Detector)
            yj = yi - 1

            # Add excitatory synapses to all detectors
            row_inds.append(xj + Detector.LEFT + (yj * DETECTOR_SIZE * len(Detector)))
            row_inds.append(xj + Detector.RIGHT + (yj * DETECTOR_SIZE * len(Detector)))
            row_inds.append(xj + Detector.UP + (yj * DETECTOR_SIZE * len(Detector)))
            row_inds.append(xj + Detector.DOWN + (yj * DETECTOR_SIZE * len(Detector)))

        # Convert row lists to numpy and add to 
        row_inds = np.asarray(row_inds, dtype=int)
        assert np.all(row_inds >= 0)
        assert np.all(row_inds < NUM_DETECTORS)
        macro_pixel_detector_exc_conn.append(row_inds)

# Loop through macro pixels
macro_pixel_detector_inh_conn = []
for yi in range(MACRO_PIXEL_SIZE):
    for xi in range(MACRO_PIXEL_SIZE):
        # Create inhibitory connection to 'left' detector associated with macropixel one to right
        row_inds = []
        if xi < (MACRO_PIXEL_SIZE - 2) and yi >= 1 and yi < (MACRO_PIXEL_SIZE - 1):
            xj = (xi - 1 + 1) * len(Detector)
            yj = yi - 1
            row_inds.append(xj + Detector.LEFT + (yj * DETECTOR_SIZE * len(Detector)))
    
        # Create inhibitory connection to 'right' detector associated with macropixel one to right
        if xi >= 2 and yi >= 1 and yi < (MACRO_PIXEL_SIZE - 1):
            xj = (xi - 1 - 1) * len(Detector)
            yj = yi - 1
            row_inds.append(xj + Detector.RIGHT + (yj * DETECTOR_SIZE * len(Detector)))
    
        # Create inhibitory connection to 'up' detector associated with macropixel one below
        if xi >= 1 and xi < (MACRO_PIXEL_SIZE - 1) and yi < (MACRO_PIXEL_SIZE - 2):
            xj = (xi - 1) * len(Detector)
            yj = yi - 1 + 1
            row_inds.append(xj + Detector.UP + (yj * DETECTOR_SIZE * len(Detector)))
    
        # Create inhibitory connection to 'down' detector associated with macropixel one above
        if xi >= 1 and xi < (MACRO_PIXEL_SIZE - 1) and yi >= 2:
            xj = (xi - 1) * len(Detector)
            yj = yi - 1 - 1
            row_inds.append(xj + Detector.DOWN + (yj * DETECTOR_SIZE * len(Detector)))
    
        # Convert row lists to numpy and add to 
        row_inds = np.asarray(row_inds, dtype=int)
        assert np.all(row_inds >= 0)
        assert np.all(row_inds < NUM_DETECTORS)
        macro_pixel_detector_inh_conn.append(row_inds)


class Visualiser:
    def __init__(self):
        cv2.namedWindow("Output")

        self.output = np.zeros((DETECTOR_SIZE, DETECTOR_SIZE, 2))
        self.output_image = np.zeros((DETECTOR_SIZE * OUTPUT_SCALE, DETECTOR_SIZE * OUTPUT_SCALE, 3),
                                     dtype=np.uint8)

        self.output_start_x, self.output_start_y = np.meshgrid(np.arange(DETECTOR_SIZE), np.arange(DETECTOR_SIZE))
        self.output_start_x *= OUTPUT_SCALE
        self.output_start_y *= OUTPUT_SCALE

        
    def update(self, detector_pop, runtime, detector_offsets):
        detector_spikes = pull_spikes(NUM_TIMESTEPS_PER_FRAME + 1, detector_pop.spike_sink, runtime)
        detector_spike_ids = np.concatenate([s[1] + o for s, o in zip(detector_spikes, detector_offsets)])

        # Unravel to get x, y and detector
        detector_spike_ids = np.unravel_index(detector_spike_ids, (DETECTOR_SIZE, DETECTOR_SIZE, len(Detector)))

        # Split detector into direction and polarity
        output_direction = (detector_spike_ids[2] & 0x2) >> 1
        output_polarity = (detector_spike_ids[2] & 0x1)
        output_positive = (output_polarity == 0)
        output_negative = (output_polarity == 1)
        positive_detector_spike_ids = (detector_spike_ids[0][output_positive], detector_spike_ids[1][output_positive], output_direction[output_positive])
        negative_detector_spike_ids = (detector_spike_ids[0][output_negative], detector_spike_ids[1][output_negative], output_direction[output_negative])
        
        # Count positive and negative spikes in each output channel
        positive_detector_sum = np.histogramdd(positive_detector_spike_ids, (DETECTOR_SIZE, DETECTOR_SIZE, 2))[0]
        negative_detector_sum = np.histogramdd(negative_detector_spike_ids, (DETECTOR_SIZE, DETECTOR_SIZE, 2))[0]
        # Split detector channel into horizontal/vertical and polarity
        #output_channel = (detector_spike_ids[2] & 0x2) >> 1
        #output_polarity = (2 * (detector_spike_ids[2] & 0x1)) - 1
        
        #print(np.sum(output_polarity))
        # Make vectorised update
        #output[detector_spike_ids[0], detector_spike_ids[1], output_channel] += output_polarity
        self.output += (positive_detector_sum - negative_detector_sum)
        self.output *= FLOW_PERSISTENCE

        # Scale output to render size
        scaled_output = np.round(self.output * OUTPUT_VECTOR_SCALE).astype(int)

        # Draw optic flow arrows
        self.output_image[:] = 0
        for i in range(DETECTOR_SIZE):
            for j in range(DETECTOR_SIZE):
                cv2.line(self.output_image, (self.output_start_x[i,j], self.output_start_y[i,j]),
                         (self.output_start_x[i,j] + scaled_output[i,j,0], self.output_start_y[i,j] + scaled_output[i, j, 1]),
                         (255, 255, 255))
        cv2.imshow("Output", self.output_image)
        return cv2.waitKey(1)
        
parser = ArgumentParser("Optic flow demo")
parser.add_argument("--device", action="store_true", help="Run model on FeNN hardware")
parser.add_argument("--time", action="store_true", help="Record detailed timings using performance counters")
parser.add_argument("--num-cores", type=int, default=1, help="Number of cores to split ")
parser.add_argument("--disassemble", action="store_true", help="Disassemble generated code")
args = parser.parse_args()

# Use backend helper to determine how connectivity will be split
num_macro_pixel_per_core = [backend.get_split_dimension((NUM_MACRO_PIXELS,), c, 0, args.num_cores, 32)
                           for c in range(args.num_cores)]
num_detector_per_core = [backend.get_split_dimension((NUM_DETECTORS,), c, 0, args.num_cores, 32)
                           for c in range(args.num_cores)]

# Determine number of sparse connectivity bits required to index each population
num_macro_pixel_sparse_connectivity_bits = int(np.ceil(np.log2(ceil_divide(max(num_macro_pixel_per_core), 32)))) + 1
num_detector_sparse_connectivity_bits = int(np.ceil(np.log2(ceil_divide(max(num_detector_per_core), 32)))) + 1

# Calculate edges
# **TODO** this really could go in split
macro_pixel_splits = np.cumsum(num_macro_pixel_per_core)[:-1]
detector_splits = np.cumsum(num_detector_per_core)[:-1]

# Generate one-to-one connectivity from input to macro-pixels
# **NOTE** downsampling happens in hardware / the code below
input_to_macro_pixel_conn = generate_one_to_one(NUM_MACRO_PIXELS)

# Split connectivity between cores
input_to_macro_pixel_conn = split_sparse_connectivity(input_to_macro_pixel_conn, macro_pixel_splits)
macro_pixel_detector_exc_conn = split_sparse_connectivity(macro_pixel_detector_exc_conn, detector_splits)
macro_pixel_detector_inh_conn = split_sparse_connectivity(macro_pixel_detector_inh_conn, detector_splits)

# Build packed connectivity
input_to_macro_pixel_conn = build_sparse_connectivity(input_to_macro_pixel_conn,
                                                      INPUT_MACRO_PIXEL_WEIGHT,
                                                      num_macro_pixel_sparse_connectivity_bits)
macro_pixel_detector_exc_conn = build_sparse_connectivity(macro_pixel_detector_exc_conn, 
                                                          MACRO_PIXEL_DETECTOR_EXC_WEIGHT, 
                                                          num_detector_sparse_connectivity_bits)
macro_pixel_detector_inh_conn = build_sparse_connectivity(macro_pixel_detector_inh_conn, 
                                                          MACRO_PIXEL_DETECTOR_INH_WEIGHT, 
                                                          num_detector_sparse_connectivity_bits)

for i in range(args.num_cores):
    print(f"Core {i}")
    print(f"\tNum macro pixels:{num_macro_pixel_per_core[i]}, Num detectors: {num_detector_per_core[i]}")

if args.num_cores == 1:
    input_size = NUM_MACRO_PIXELS
elif args.num_cores == 2:
    # **YUCK** figure out where the INPUT should be split to match the postsynaptic split
    last_pre_core_0 = next((len(input_to_macro_pixel_conn[0]) -1 - i) 
                           for i, r in enumerate(reversed(input_to_macro_pixel_conn[0]))
                           if np.any(r != 0))
    first_pre_core_1 = next(i for i, r in enumerate(input_to_macro_pixel_conn[1])
                            if np.any(r != 0))
    print(f"Last input neuron on core 0 = {last_pre_core_0}")
    print(f"First input neuron on core 1 = {first_pre_core_1}")

    # Slice up input weights
    input_to_macro_pixel_conn[0] = input_to_macro_pixel_conn[0][:last_pre_core_0 + 1]
    input_to_macro_pixel_conn[1] = input_to_macro_pixel_conn[1][first_pre_core_1:]

    # **YUCK** pad to maximum number of rows
    input_size = max(input_to_macro_pixel_conn[0].shape[0], 
                     input_to_macro_pixel_conn[1].shape[0])
    input_to_macro_pixel_conn[0] = np.pad(input_to_macro_pixel_conn[0], 
                                          ((0, input_size - input_to_macro_pixel_conn[0].shape[0]), (0, 0)))
    input_to_macro_pixel_conn[1] = np.pad(input_to_macro_pixel_conn[1], 
                                          ((0, input_size - input_to_macro_pixel_conn[1].shape[0]), (0, 0)))
else:
    assert False

print(f"Input size: {input_size}")

log_appender = backend.ConsoleAppender()
backend.init_logging(log_appender, backend.PlogSeverity.DEBUG)

# If we are running on device
if args.device:
    event_camera = backend.GenX320()
    event_input = event_camera.source
# Otherwise
else:
    # Load raw courtyard data
    # **NOTE** prophesee compressed hdf5 load is incredible annoying to setup!
    courtyard_data = np.load("courtyard.npy")

    # Only keep on events
    courtyard_data = courtyard_data[courtyard_data["p"]]
    
    # Downsample to macro-pixel resolution
    courtyard_data["x"] //= KERNEL_SIZE
    courtyard_data["y"] //= KERNEL_SIZE

    assert np.all(courtyard_data["x"] < MACRO_PIXEL_SIZE)
    assert np.all(courtyard_data["y"] < MACRO_PIXEL_SIZE)
    
    # Determine which frame each event is destined for
    event_frame = courtyard_data["t"] // (33 * 1000)

    # Count events per-frame and use to split event data into frames
    events_per_frame = np.bincount(event_frame)
    events_per_frame = np.cumsum(events_per_frame)
    timestep_events = np.split(courtyard_data, events_per_frame)
    
    # **YUCK** remove first and final empty frame
    assert(len(timestep_events[-1]) == 0)
    timestep_events = timestep_events[1:-1]

    # Loop through frames
    courtyard_frames = []
    max_events_per_frame = 0
    for i, e in enumerate(timestep_events):
        event_ids = np.ravel_multi_index((e["y"], e["x"]), (MACRO_PIXEL_SIZE, MACRO_PIXEL_SIZE))
        event_frame_times = (e["t"] // 1000) - (33 * (i + 1))
        if args.num_cores == 1:
            # **YUCK** truncate events
            event_ids = event_ids[:min(len(event_ids), 20000)]
            event_frame_times = event_frame_times[:min(len(event_frame_times), 20000)]
            
            # Build spike array and add to list
            spike_array = build_spike_array(event_frame_times, event_ids)
            max_events_per_frame = max(max_events_per_frame, len(spike_array))
            courtyard_frames.append((spike_array,))
        elif args.num_cores == 2:
            # Build array from spike event IDs which need to be send to core 0
            core0_mask = (event_ids <= last_pre_core_0)
            core0_event_frame_times = event_frame_times[core0_mask]
            core0_event_ids = event_ids[core0_mask]

            # **YUCK** truncate events
            core0_event_ids = core0_event_ids[:min(len(core0_event_ids), 20000)]
            core0_event_frame_times = core0_event_frame_times[:min(len(core0_event_frame_times), 20000)]

            core0_spike_array = build_spike_array(core0_event_frame_times, core0_event_ids)
            
            # Build array from spike event IDs which need to be send to core 1
            core1_mask = (event_ids >= first_pre_core_1)
            core1_event_frame_times = event_frame_times[core1_mask]
            core1_event_ids = event_ids[core1_mask] - first_pre_core_1

            # **YUCK** truncate events
            core1_event_ids = core1_event_ids[:min(len(core1_event_ids), 20000)]
            core1_event_frame_times = core1_event_frame_times[:min(len(core1_event_frame_times), 20000)]

            core1_spike_array = build_spike_array(core1_event_frame_times, core1_event_ids)

            # Update max spike count and add spike arrays to list
            max_events_per_frame = max(max_events_per_frame, len(core0_spike_array), len(core1_spike_array))
            courtyard_frames.append((core0_spike_array, core1_spike_array))
        else:
            assert False

    # Count maximum events per frame and build event source buffer
    print(f"Max events per frame: {max_events_per_frame}")
    event_input = backend.EventSourceBuffer((input_size,), max_events_per_frame, name="input_events")


# Neurons
macro_pixel_pop = CUBALIF(backend, (NUM_MACRO_PIXELS,), 
                          tau_m=20.0, tau_syn=5.0, v_thresh=10.0, name="MacroPixel")

detector_pop = CUBALIFIE(backend, (NUM_DETECTORS,), 
                         tau_m=20.0, tau_syn_exc=25.0, tau_syn_inh=50.0, 
                         v_thresh=10.0, num_timesteps=NUM_TIMESTEPS_PER_FRAME, name="Detector")

# Synapses
downsample_pop = SparseLinear(backend, event_input, macro_pixel_pop.i, weight_dtype="s6_9_sat_t", 
                              max_row_length=sum(c.shape[1] for c in input_to_macro_pixel_conn), 
                              num_sparse_connectivity_bits=num_macro_pixel_sparse_connectivity_bits,
                              name="EventCamMacroPixel")
macro_pixel_detector_exc_pop = SparseLinear(backend, macro_pixel_pop.out_spikes, 
                                            detector_pop.i_exc, weight_dtype="s10_5_sat_t", 
                                            max_row_length=sum(c.shape[1] for c in macro_pixel_detector_exc_conn),
                                            num_sparse_connectivity_bits=num_detector_sparse_connectivity_bits, 
                                            name="MacroPixelDetectorExc")
macro_pixel_detector_inh_pop = SparseLinear(backend, macro_pixel_pop.out_spikes, 
                                            detector_pop.i_inh, weight_dtype="s10_5_sat_t", 
                                            max_row_length=sum(c.shape[1] for c in macro_pixel_detector_inh_conn),
                                            num_sparse_connectivity_bits=num_detector_sparse_connectivity_bits, 
                                            name="MacroPixelDetectorInh")

# Initialisation
macro_pixel_i_zero = Memset(backend, macro_pixel_pop.i, name="zero_i")
detector_e_zero = Memset(backend, detector_pop.i_exc, name="zero_i_exc")
detector_i_zero = Memset(backend, detector_pop.i_inh, name="zero_i_inh")

# Group processes
i_zero_processes = backend.ProcessGroup([macro_pixel_i_zero.process,
                                         detector_e_zero.process, 
                                         detector_i_zero.process])
neuron_update_processes = backend.ProcessGroup([macro_pixel_pop.process, 
                                                detector_pop.process])
synapse_update_processes = backend.ProcessGroup([macro_pixel_detector_exc_pop.process,
                                                 macro_pixel_detector_inh_pop.process,
                                                 downsample_pop.process])

# Create init kernel
init_kernel = backend.SimpleKernel([i_zero_processes])

# Create simulation kernel
sim_kernel = backend.SimulationLoopKernel(
    NUM_TIMESTEPS_PER_FRAME, [synapse_update_processes, neuron_update_processes],
    [], [])

# Create runtime
runtime_params = {"neuron_update_rounding_mode": backend.RoundingMode.NEAREST}
runtime = (backend.RuntimeHW([init_kernel, sim_kernel], args.num_cores, **runtime_params) if args.device 
           else backend.RuntimeSim([init_kernel, sim_kernel], args.num_cores, **runtime_params))


# Disassemble if required
if args.disassemble:
    print("Init:")
    code = runtime.get_kernel_code(init_kernel)
    for i, c in enumerate(code):
        print(f"{i * 4} : {backend.disassemble(c)}")

    print("Simulation:")
    code = runtime.get_kernel_code(sim_kernel)
    for i, c in enumerate(code):
        print(f"{i * 4} : {backend.disassemble(c)}")

# Allocate memory for model
runtime.allocate()

print(input_to_macro_pixel_conn[0].shape)
# Copy connectivity
copy_and_push(np.concatenate(input_to_macro_pixel_conn, axis=1), downsample_pop.weight, runtime)
copy_and_push(np.concatenate(macro_pixel_detector_exc_conn, axis=1), macro_pixel_detector_exc_pop.weight, runtime)
copy_and_push(np.concatenate(macro_pixel_detector_inh_conn, axis=1), macro_pixel_detector_inh_pop.weight, runtime)


# Initialise membrane voltages
# **TODO** use init kernel
zero_and_push(macro_pixel_pop.v, runtime)
zero_and_push(detector_pop.v, runtime)

zero_and_push(detector_pop.spike_sink, runtime)

# Initialise
print("Initialising")
runtime.run(init_kernel)


input_spike_views = get_views(runtime, event_input)

visualiser = Visualiser()
    
# **TEMP** run 10 frames
detector_offsets = np.concatenate(([0], detector_splits))
if args.device:
    # Configure downsampling
    runtime.downsampler.x_scale = 0.125
    runtime.downsampler.y_scale = 0.125
    runtime.downsampler.set_polarity_control(True, False, True)
    runtime.downsampler.set_core_range(800, 800)

    # Configure biases and ERC
    runtime.genx320.set_bias_low()
    runtime.genx320.enable_erc(20000.0)
    runtime.genx320.start_streaming()
    
    while True:
        runtime.run(sim_kernel)
        
        visualiser.update(detector_pop, runtime, detector_offsets)

    runtime.genx320.stop_streaming()
else:
    for i, f in enumerate(courtyard_frames):
        print(f"{i}/{len(courtyard_frames)}")
        # Copy data to array host pointer
        for a, v in zip(f, input_spike_views):
            v[:len(a)] = a
        runtime.push_state_to_device(event_input)

        # Simulate
        runtime.run(sim_kernel)
        
        visualiser.update(detector_pop, runtime, detector_offsets)

