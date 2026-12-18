import csv
import matplotlib.pyplot as plt
import numpy as np
import pyfenn.fenn_backend as backend

from pyfenn.models import DenseLinear, SparseLinear, Memset, RNGInit
from pyfenn.utils import PythonLogAppender

from pyfenn.utils import (build_sparse_connectivity, ceil_divide,
                          copy_and_push, generate_fixed_prob, pull_spikes,
                          seed_and_push, split_sparse_connectivity, zero_and_push)

from tqdm.auto import tqdm
from time import perf_counter

class Poisson:
    def __init__(self, backend, shape, rate: float, sleep_steps: int,
                 num_timesteps: int = 1, name: str = ""):
        self.shape = shape
        
        threshold = np.exp(-rate * (1.0 / 1000.0))

        self.i = backend.Variable(self.shape, "s2_13_sat_t", name=f"{name}_I")
     
        channel = backend.EventChannel((num_timesteps + 1,) + self.shape, self.shape,
                                       True, name=f"{name}_out_spikes")
        self.spike_sink = channel.sink
        self.out_spikes = channel.source
        self.process = backend.NeuronUpdateProcess(
            f"""
            if(fennrand() >= {threshold}h15) {{
               Spike();
            }}
            """,
            {"I": self.i}, {"Spike": backend.SlicedEventSink(self.spike_sink, True)},
            name=name)


def build_dense_connectivity(row_ind, weight, num_post):
    weights = np.zeros((len(row_ind), num_post), dtype=np.int16)
    for i, r in enumerate(row_ind):
        weights[i, r] = weight
    return weights

def simulate_fenn(device, num_cores, num_neurons=2048, num_timesteps=1000, dense=False,
                  probability_connection=0.1, rate=10.0, sleep_steps=0, use_dram_for_weights=True, disassemble_code=False):
    
    
    # Use backend helper to determine how connectivity will be split
    num_neurons_per_core = [backend.get_split_dimension((num_neurons,), c, 0, num_cores, 32)
                            for c in range(num_cores)]
    
    # Calculate edges
    # **TODO** this really could go in split
    neuron_splits = np.cumsum(num_neurons_per_core)[:-1]
    
    num_sparse_connectivity_bits = int(np.ceil(np.log2(ceil_divide(num_neurons, 32)))) + 1

    num_timestep_spike_bytes = ceil_divide(num_neurons, 32) * 4
    recording_memory = num_cores * 46
    num_blocks = ceil_divide(num_timesteps, (recording_memory * 1024) // num_timestep_spike_bytes)
    num_timesteps_per_block = int(round(num_timesteps / num_blocks))

    print(f"\t{num_neurons} neurons")

    # Generate connectivity matrices
    conn = generate_fixed_prob(num_neurons, num_neurons, probability_connection)
    
    if dense:
        conn = build_dense_connectivity(conn, 0, num_neurons)
        
    else:
        # Split connectivity between cores
        conn = split_sparse_connectivity(conn, neuron_splits)
        
        conn = build_sparse_connectivity(conn, 0, num_sparse_connectivity_bits)
       
        for i in range(num_cores):
            print(f"Core {i}")
            print(f"\tNum neurons:{num_neurons_per_core[i]}")
            print(f"\tStride:{conn[i].shape[1]}")
            print(f"\tMean row length:{np.average(conn[i][:,0]) * 32}")

    # Neurons
    neuron_pop = Poisson(backend, (num_neurons,), rate=rate, sleep_steps=sleep_steps,
                  num_timesteps=num_timesteps_per_block, name="neuron_pop")

    # Synapses
    if dense:
        syn_pop = DenseLinear(backend, neuron_pop.out_spikes, neuron_pop.i,
                              weight_dtype="s2_13_sat_t", name="syn_pop")
    else:
        syn_pop = SparseLinear(backend, neuron_pop.out_spikes, neuron_pop.i,
                               weight_dtype="s2_13_sat_t", max_row_length=sum(c.shape[1] for c in conn),
                               num_sparse_connectivity_bits=num_sparse_connectivity_bits,
                               name="syn_pop")
        
    # Initialisation
    i_zero = Memset(backend, neuron_pop.i, name="zero_i")
    rng_init = RNGInit(backend, num_cores)

    # Group processes
    perf_counters = ["num_instructions", "num_clock_cycles", "num_slave_buffer_overflows"]
    i_zero_processes = backend.ProcessGroup([rng_init.process, i_zero.process])
    neuron_update_processes = backend.ProcessGroup([neuron_pop.process],
                                                   perf_counters)
    synapse_update_processes = backend.ProcessGroup([syn_pop.process],
                                                    perf_counters)

    # Create init kernel
    init_kernel = backend.SimpleKernel([i_zero_processes])

    # Create simulation kernel
    sim_kernel = backend.SimulationLoopKernel(
        num_timesteps_per_block, [synapse_update_processes, neuron_update_processes],
        [], [])
    
    # Create runtime
    runtime_params = {"use_dram_for_weights": use_dram_for_weights, "dma_buffer_size": 64 * 1024 * 1024}
    runtime = (backend.RuntimeHW([init_kernel, sim_kernel], num_cores, **runtime_params) if device
               else backend.RuntimeSim([init_kernel, sim_kernel], num_cores, **runtime_params))

    # Disassemble if required
    if disassemble_code:
        print("\tInit:")
        for i, c in enumerate(runtime.get_kernel_code(init_kernel)):
            print(f"\t\t{i * 4} : {backend.disassemble(c)}")

        print("\\tSimulation:")
        for i, c in enumerate(runtime.get_kernel_code(sim_kernel)):
            print(f"\t\t{i * 4} : {backend.disassemble(c)}")

    # Allocate memory for model
    runtime.allocate()

    zero_and_push(neuron_pop.spike_sink, runtime)
    seed_and_push(rng_init.seed, runtime)

    # Copy connectivity
    if dense:
        copy_and_push(conn, syn_pop.weight, runtime)
    else:
        copy_and_push(np.concatenate(conn, axis=1), syn_pop.weight, runtime)

    # Set init instructions
    print("\tInitialising")
    runtime.run(init_kernel)

    # Set sim instructions
    print(f"\tSimulating {num_blocks} block of {num_timesteps_per_block} timesteps")

    # Loop through simulation blocks
    sim_time = 0.0
    spike_times = []
    spike_ids = []
    neuron_offsets = np.concatenate(([0], neuron_splits))
    block_start_timestep = 0
    for b in range(num_blocks):
        # Simulate block
        start_time = perf_counter()
        runtime.run(sim_kernel)
        sim_time += (perf_counter() - start_time)

        # Pull excitatory spikes and add to lists
        block_spikes = pull_spikes(num_timesteps_per_block + 1, neuron_pop.spike_sink, runtime)
        spike_times.extend(s[0] + block_start_timestep for s in block_spikes)
        spike_ids.extend(s[1] + o for s, o in zip(block_spikes, neuron_offsets))

        # Update start time of next timestep
        block_start_timestep += num_timesteps_per_block

    spike_times = np.concatenate(spike_times)
    spike_ids = np.concatenate(spike_ids)
    
    print(f"\tSimulation time {sim_time}")
    neuron_update_cycles = sum(runtime.read_performance_counter(neuron_update_processes, 'num_clock_cycles'))
    neuron_update_instructions = sum(runtime.read_performance_counter(neuron_update_processes, 'num_instructions'))
    neuron_num_slave_buffer_overflows = sum(runtime.read_performance_counter(neuron_update_processes, 'num_slave_buffer_overflows'))
    
    synapse_update_cycles = runtime.read_performance_counter(synapse_update_processes, 'num_clock_cycles')[0]
    synapse_update_instructions = runtime.read_performance_counter(synapse_update_processes, 'num_instructions')[0]
    synapse_num_slave_buffer_overflows = runtime.read_performance_counter(synapse_update_processes, 'num_slave_buffer_overflows')[0]
    
    print(f"Neuron update {neuron_update_cycles} cycles, {neuron_update_instructions} instruction ({neuron_update_instructions / neuron_update_cycles})")
    print(f"Synapse update {synapse_update_cycles} cycles, {synapse_update_instructions} instruction ({synapse_update_instructions / synapse_update_cycles})")
    print(f"Slave buffer overflows: {neuron_num_slave_buffer_overflows + synapse_num_slave_buffer_overflows}")
    
    return (spike_times, spike_ids, sim_time, neuron_update_instructions,
            synapse_update_instructions, neuron_update_cycles, synapse_update_cycles,
            sum(c.shape[1] for c in conn))


log_appender = backend.ConsoleAppender()
backend.init_logging(log_appender, backend.PlogSeverity.INFO)

plot = True
device = False
num_cores = 2
with open(f"throughput_{device}_perf.csv", "w") as csv_file:
    csv_writer = csv.writer(csv_file, delimiter=",")
    
    csv_writer.writerow(["Num neurons", "Using DRAM for weights", "Dense connectivity",
                         "Probability of connection", "Num spikes", "Simulation time [s]", "Num neuron update instructions", "Num event processing instructions",
                         "Num neuron update cycles", "Num event processing cycles", "Stride"])

    # Build configs
    #configs = [(e, True, 0.1) for e in range(1024, 25601, 1024)] 
    configs = [(e, True, 0.1) for e in range(1024, 4097, 1024)] 
    
    if plot:
        fig, axes = plt.subplots(2, len(configs), sharex="col", squeeze=False)
    
    # Loop through configurations
    for j, (num_neurons, use_dram_for_weights, probability_connection) in enumerate(configs):
        # Run simulation
        print(f"{num_neurons} neurons using {'DRAM' if use_dram_for_weights else 'URAM'} for weights, running on {num_cores} cores")
        
        # Loop through dense and sparse
        for i, dense in enumerate([True, False]):
            data = simulate_fenn(device, num_cores, num_neurons=num_neurons, num_timesteps=100,
                                 dense=dense, probability_connection=probability_connection,
                                 use_dram_for_weights=use_dram_for_weights, disassemble_code=False)
            
            # Write CSV
            csv_writer.writerow([num_neurons, use_dram_for_weights, dense, probability_connection,
                                 len(data[0])] + list(data[2:]))
            
            if plot:
                axes[i, j].scatter(data[0], data[1], s=1)
    
if plot:
    for i in range(axes.shape[0]):
        axes[i,0].set_ylabel("Neuron ID")
    for j in range(axes.shape[1]):
        axes[-1,j].set_ylabel("Time [ms]")
    plt.show();
