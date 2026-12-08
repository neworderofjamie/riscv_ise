import numpy as np
import matplotlib.pyplot as plt

from argparse import ArgumentParser
import pyfenn.fenn_backend as backend
from pyfenn.models import RNGInit

from pyfenn.utils import get_views, seed_and_push, zero_and_push
from scipy.stats import poisson

class Poisson:
    def __init__(self, backend, shape, rate: float):
        self.shape = shape
        self.num_spikes = backend.Variable(self.shape, "int16_t")

        exp_minus_lambda = np.exp(-(rate / 1000))
        self.process = backend.NeuronUpdateProcess(
            f"""
            s1_14_t p = 1.0h14;
            NumSpikes = 0;
            do
            {{
                ++NumSpikes;
                p *= fennrand();
            }} while (p > {exp_minus_lambda}h14);
            --NumSpikes;
            """,
            {"NumSpikes": self.num_spikes},
            {})


parser = ArgumentParser("Poisson generator")
parser.add_argument("--device", action="store_true", help="Run model on FeNN hardware")
parser.add_argument("--disassemble", action="store_true", help="Disassemble generated code")
parser.add_argument("--num-samples", type=int, default=100, help="Number of samples each neuron should generate")
parser.add_argument("--num-generators", type=int, default=32, help="Number of generators")
parser.add_argument("--rate", type=float, default=5000.0, help="Rate in spikes/second each neuron should generate at")
args = parser.parse_args()

log_appender = backend.ConsoleAppender()
backend.init_logging(log_appender, backend.PlogSeverity.DEBUG)

# Model
rng_init = RNGInit(backend)
poisson_process = Poisson(backend, (args.num_samples + 1, args.num_generators), args.rate)

# Group processes
init_processes = backend.ProcessGroup([rng_init.process])
update_processes = backend.ProcessGroup([poisson_process.process])

# Create init kernel
init_kernel = backend.SimpleKernel([init_processes])


# Create simulation kernel
sim_kernel = backend.SimulationLoopKernel(
    args.num_samples, [update_processes],
    [], [])
    
# Create runtime
runtime = (backend.RuntimeHW([init_kernel, sim_kernel], 1) if args.device 
           else backend.RuntimeSim([init_kernel, sim_kernel], 1))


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

# Get array and view
seed_and_push(rng_init.seed, runtime)

# Initialise
print("Initialising")
runtime.run(init_kernel)

# Set simulation instruction and run
print("Simulating")
runtime.run(sim_kernel)

runtime.pull_state_from_device(poisson_process.num_spikes)
num_spikes_views = get_views(runtime, poisson_process.num_spikes)

# Remove first timestep of data
num_spikes_view = np.concatenate(num_spikes_views)[1:,:].flatten()
x = np.arange(np.amin(num_spikes_view), 1 + np.amax(num_spikes_view))

fig, axis = plt.subplots()
axis.hist(num_spikes_view, bins=x - 0.5, density=True)
axis.plot(x, poisson.pmf(x, args.rate / 1000.0))
axis.set_xlabel("k")
axis.set_ylabel("P(x=k)")
plt.show()


