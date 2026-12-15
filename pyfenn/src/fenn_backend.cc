// Standard C++ includes
#include <optional>
#include <sstream>

// PyBind11 includes
#include <pybind11/functional.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

// Frontend includes
#include "frontend/process_group.h"

// FeNN common includes
#include "fenn/common/downsampler.h"
#include "fenn/common/logging.h"
#include "fenn/common/genx_320.h"
#include "fenn/common/genx320_bias.h"

// FeNN disassembler includes
#include "fenn/disassembler/disassembler.h"

// FeNN compiler includes
#include "fenn/compiler/compiler.h"

// FeNN backend includes
#include "fenn/backend/events.h"
#include "fenn/backend/kernel.h"
#include "fenn/backend/process.h"
#include "fenn/backend/runtime.h"
#include "fenn/backend/runtime_hw.h"
#include "fenn/backend/runtime_sim.h"
#include "fenn/backend/utils.h"
#include "fenn/backend/variable.h"

// Doc strings
#include "fenn_backend_doc_strings.h"

using namespace pybind11::literals;
using namespace FeNN;


//----------------------------------------------------------------------------
// Macros
//----------------------------------------------------------------------------
#define WRAP_ENUM(NS, ENUM, VAL) .value(#VAL, NS::ENUM::VAL, DOC(FeNN, NS, ENUM, VAL))
#define WRAP_METHOD(NAME, NS, CLASS, METH) .def(NAME, &NS::CLASS::METH, DOC(FeNN, NS, CLASS, METH))
#define WRAP_PROPERTY_GETTER(NAME, NS, CLASS, METH_STEM) .def_property_readonly(NAME, &NS::CLASS::get##METH_STEM, DOC(FeNN, NS, CLASS, get##METH_STEM))
#define WRAP_PROPERTY_RO(NAME, NS, CLASS, METH_STEM) .def_property_readonly(NAME, &NS::CLASS::get##METH_STEM, DOC(FeNN, NS, CLASS, m_##METH_STEM))
#define WRAP_PROPERTY_RO_SHOULD(NAME, NS, CLASS, METH_STEM) .def_property_readonly(NAME, &NS::CLASS::should##METH_STEM, DOC(FeNN, NS, CLASS, m_##METH_STEM))

//----------------------------------------------------------------------------
// _fenn_backend
//----------------------------------------------------------------------------
PYBIND11_MODULE(_fenn_backend, m) 
{
    pybind11::module_::import("pyfenn._frontend");

    //------------------------------------------------------------------------
    // Enumerations
    //------------------------------------------------------------------------	
    pybind11::enum_<Compiler::RoundingMode>(m, "RoundingMode")
        WRAP_ENUM(Compiler, RoundingMode, TO_ZERO)
        WRAP_ENUM(Compiler, RoundingMode, NEAREST)
        WRAP_ENUM(Compiler, RoundingMode, STOCHASTIC);

    //------------------------------------------------------------------------
    // Free functions
    //------------------------------------------------------------------------
    m.def("init_logging", &FeNN::Common::Logging::init,
          pybind11::arg("common_level"), pybind11::arg("assembler_level"), 
          pybind11::arg("backend_level"), pybind11::arg("compiler_level"),
          pybind11::arg("ise_level"), pybind11::arg("common_appender"), 
          pybind11::arg("assembler_appender"), 
          pybind11::arg("backend_appender"), 
          pybind11::arg("compiler_appender"), pybind11::arg("ise_appender"));

    m.def("disassemble", 
        [](uint32_t instruction) -> std::optional<std::string> 
        {
            try {
                std::ostringstream ss;
                Disassembler::disassemble(ss, instruction);
                return ss.str();
            }
            catch(const std::runtime_error&) {
                return std::nullopt;
            }
        });
    
    m.def("get_split_dimension", &Backend::Utils::getSplitDimension,
          pybind11::arg("shape"), pybind11::arg("split"), 
          pybind11::arg("split_dimension"), pybind11::arg("num_splits"), 
          pybind11::arg("split_granularity"));

    //------------------------------------------------------------------------
    // fenn_backend.EventSourceBuffer
    //------------------------------------------------------------------------
    pybind11::class_<Backend::EventSourceBuffer, Frontend::EventSourceBuffer, std::shared_ptr<Backend::EventSourceBuffer>>(m, "EventSourceBuffer", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::EventSourceBuffer::create),
             pybind11::arg("shape"), pybind11::arg("max_events"),
             pybind11::arg("name") = "");
        
    //------------------------------------------------------------------------
    // fenn_backend.EventSinkBuffer
    //------------------------------------------------------------------------
    pybind11::class_<Backend::EventSinkBuffer, Frontend::EventSinkBuffer, std::shared_ptr<Backend::EventSinkBuffer>>(m, "EventSinkBuffer", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::EventSinkBuffer::create),
             pybind11::arg("shape"), pybind11::arg("name") = "");

    //------------------------------------------------------------------------
    // fenn_backend.EventChannel
    //------------------------------------------------------------------------
    pybind11::class_<Backend::EventChannel, Frontend::EventChannel, std::shared_ptr<Backend::EventChannel>>(m, "EventChannel")
        .def(pybind11::init(static_cast<std::shared_ptr<Backend::EventChannel>(*)(const std::vector<size_t>&, 
                                                                                  const std::vector<size_t>&, 
                                                                                  bool, const std::string&)>(&Backend::EventChannel::create)),
             pybind11::arg("sink_shape"), pybind11::arg("source_shape"),
             pybind11::arg("record") = false,
             pybind11::arg("name") = "")
        .def(pybind11::init(static_cast<std::shared_ptr<Backend::EventChannel>(*)(const std::vector<size_t>&,  
                                                                                  const std::string&)>(&Backend::EventChannel::create)),
             pybind11::arg("shape"), pybind11::arg("name") = "");
     
     //------------------------------------------------------------------------
    // fenn_backend.GenX320
    //------------------------------------------------------------------------
    pybind11::class_<Backend::GenX320, Frontend::ModelComponent, std::shared_ptr<Backend::GenX320>>(m, "GenX320")
        .def(pybind11::init(&Backend::GenX320::create),
             pybind11::arg("shape"))
        
        WRAP_PROPERTY_RO("source", Backend, GenX320, Source);

    //------------------------------------------------------------------------
    // fenn_backend.Variable
    //------------------------------------------------------------------------
    pybind11::class_<Backend::Variable, Frontend::Variable, std::shared_ptr<Backend::Variable>>(m, "Variable")
        .def(pybind11::init(&Backend::Variable::create),
             pybind11::arg("shape"), pybind11::arg("type"), pybind11::arg("name") = "");

    //------------------------------------------------------------------------
    // fenn_backend.NeuronUpdateProcess
    //------------------------------------------------------------------------
    pybind11::class_<Backend::NeuronUpdateProcess, Frontend::NeuronUpdateProcess, std::shared_ptr<Backend::NeuronUpdateProcess>>(m, "NeuronUpdateProcess", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::NeuronUpdateProcess::create),
             pybind11::arg("code"), pybind11::arg("variables"), 
             pybind11::arg("output_event_sinks") /*= {}*/,
             pybind11::arg("default_scalar_literal_type") = CompilerFrontend::Type::S8_7,
             pybind11::arg("name") = "");

    //------------------------------------------------------------------------
    // fenn_backend.DenseEventPropagationProcess
    //------------------------------------------------------------------------
    pybind11::class_<Backend::DenseEventPropagationProcess, Frontend::EventPropagationProcess, std::shared_ptr<Backend::DenseEventPropagationProcess>>(m, "DenseEventPropagationProcess", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::DenseEventPropagationProcess::create),
             pybind11::arg("input_event_source"), 
             pybind11::arg("weight"), pybind11::arg("target"),
             pybind11::arg("name") = "");
    
    //------------------------------------------------------------------------
    // fenn_backend.SparseEventPropagationProcess
    //------------------------------------------------------------------------
    pybind11::class_<Backend::SparseEventPropagationProcess, Frontend::EventPropagationProcess, std::shared_ptr<Backend::SparseEventPropagationProcess>>(m, "SparseEventPropagationProcess", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::SparseEventPropagationProcess::create),
             pybind11::arg("input_event_source"), 
             pybind11::arg("weight"), pybind11::arg("target"),
             pybind11::arg("num_sparse_connectivity_bits"),
             pybind11::arg("name") = "");
    
    //------------------------------------------------------------------------
    // fenn_backend.DelayEventPropagationProcess
    //------------------------------------------------------------------------
    pybind11::class_<Backend::DelayEventPropagationProcess, Frontend::EventPropagationProcess, std::shared_ptr<Backend::DelayEventPropagationProcess>>(m, "DelayEventPropagationProcess", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::DelayEventPropagationProcess::create),
             pybind11::arg("input_event_source"), 
             pybind11::arg("weight"), pybind11::arg("target"),
             pybind11::arg("num_delay_bits"),
             pybind11::arg("name") = "");

    //------------------------------------------------------------------------
    // fenn_backend.RNGInitProcess
    //------------------------------------------------------------------------
    pybind11::class_<Backend::RNGInitProcess, Frontend::RNGInitProcess, std::shared_ptr<Backend::RNGInitProcess>>(m, "RNGInitProcess", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::RNGInitProcess::create),
             pybind11::arg("seed"), pybind11::arg("name") = "");
    
    //------------------------------------------------------------------------
    // fenn_backend.DendriticDelayUpdateProcess
    //------------------------------------------------------------------------
    pybind11::class_<Backend::DendriticDelayUpdateProcess, Frontend::DendriticDelayUpdateProcess, std::shared_ptr<Backend::DendriticDelayUpdateProcess>>(m, "DendriticDelayUpdateProcess", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::DendriticDelayUpdateProcess::create),
             pybind11::arg("delay_buffer"), pybind11::arg("target"), 
             pybind11::arg("name") = "");

    //------------------------------------------------------------------------
    // fenn_backend.MemsetProcess
    //------------------------------------------------------------------------
    pybind11::class_<Backend::MemsetProcess, Frontend::MemsetProcess, std::shared_ptr<Backend::MemsetProcess>>(m, "MemsetProcess", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::MemsetProcess::create),
             pybind11::arg("target"), pybind11::arg("name") = "");

    //------------------------------------------------------------------------
    // fenn_backend.BroadcastProcess
    //------------------------------------------------------------------------
    pybind11::class_<Backend::BroadcastProcess, Frontend::Process, std::shared_ptr<Backend::BroadcastProcess>>(m, "BroadcastProcess", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::BroadcastProcess::create),
             pybind11::arg("source"), pybind11::arg("target"), pybind11::arg("name") = "");
    
    //------------------------------------------------------------------------
    // fenn_backend.SimpleKernel
    //------------------------------------------------------------------------
    pybind11::class_<Backend::SimpleKernel, Frontend::SimpleKernel, std::shared_ptr<Backend::SimpleKernel>>(m, "SimpleKernel", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::SimpleKernel::create),
             pybind11::arg("process_groups"), pybind11::arg("name") = "");
    
    //------------------------------------------------------------------------
    // fenn_backend.SimpleKernel
    //------------------------------------------------------------------------
    pybind11::class_<Backend::SimulationLoopKernel, Frontend::SimulationLoopKernel, std::shared_ptr<Backend::SimulationLoopKernel>>(m, "SimulationLoopKernel", pybind11::multiple_inheritance())
        .def(pybind11::init(&Backend::SimulationLoopKernel::create),
             pybind11::arg("num_timesteps"), pybind11::arg("timestep_process_groups"), 
             pybind11::arg("begin_process_groups"), pybind11::arg("end_process_groups"), 
             pybind11::arg("target_clock_cycles") = std::nullopt, pybind11::arg("name") = "");

    //------------------------------------------------------------------------
    // fenn_backend.GenX320Interface
    //------------------------------------------------------------------------
    pybind11::class_<FeNN::Common::GenX320>(m, "GenX320Interface")
        .def("start_streaming", 
             [](FeNN::Common::GenX320 &genx320)
             {
                 genx320.startStreaming(FeNN::Common::StreamingSource::PIXEL_ARRAY);
             })
        .def("stop_streaming", &FeNN::Common::GenX320::stopStreaming)
        .def("enable_erc", &FeNN::Common::GenX320::enableERC,
            pybind11::arg("events_per_second"))
        .def("disable_erc", &FeNN::Common::GenX320::disableERC)
        .def("set_bias_low", 
            [](FeNN::Common::GenX320 &genx320)
            {
                genx320.setBias<FeNN::Common::Bias::Diff>(41);
                genx320.setBias<FeNN::Common::Bias::DiffOff>(19);
                genx320.setBias<FeNN::Common::Bias::DiffOn>(24);
                genx320.setBias<FeNN::Common::Bias::FO>(19);
                genx320.setBias<FeNN::Common::Bias::HPF>(0);
                genx320.setBias<FeNN::Common::Bias::Refr>(0);
            });
    
    //------------------------------------------------------------------------
    // fenn_backend.Downsampler
    //------------------------------------------------------------------------
    pybind11::class_<FeNN::Common::Downsampler>(m, "Downsampler")
        .def_property("x_scale", pybind11::cpp_function(), &FeNN::Common::Downsampler::setXScale)
        .def_property("y_scale", pybind11::cpp_function(), &FeNN::Common::Downsampler::setYScale)
        .def("set_polarity_control", &FeNN::Common::Downsampler::setPolarityControl,
             pybind11::arg("pass_on"), pybind11::arg("pass_off"), pybind11::arg("merge_polarities"))
        .def("set_core_range", &FeNN::Common::Downsampler::setCoreRange,
             pybind11::arg("core_0_max"), pybind11::arg("core_1_min"));

    //------------------------------------------------------------------------
    // fenn_backend.Runtime
    //------------------------------------------------------------------------
    pybind11::class_<Backend::Runtime, Frontend::Runtime>(m, "Runtime")
        WRAP_METHOD("get_kernel_code", Backend, Runtime, getKernelCode)
        
        .def("dump_memories", &Backend::Runtime::dumpMemories,
             pybind11::arg("prefix") = "");

    //------------------------------------------------------------------------
    // fenn_backend.RuntimeHW
    //------------------------------------------------------------------------
    pybind11::class_<Backend::RuntimeHW, Backend::Runtime>(m, "RuntimeHW")
        .def(pybind11::init<const std::vector<std::shared_ptr<const Frontend::Kernel>>&, 
             size_t, bool, bool, Compiler::RoundingMode, size_t>(),
             pybind11::arg("kernels"), pybind11::arg("num_devices"),
             pybind11::arg("use_dram_for_weights") = false, 
             pybind11::arg("keep_params_in_registers") = true,
             pybind11::arg("neuron_update_rounding_mode") = Compiler::RoundingMode::NEAREST,
             pybind11::arg("dma_buffer_size") = 512 * 1024)
        .def_property_readonly("genx320", 
            [](Backend::RuntimeHW &runtime)
            {
                return runtime.getDeviceControl().getGenX320();
            })
        .def_property_readonly("downsampler", 
            [](Backend::RuntimeHW &runtime)
            {
                return runtime.getDeviceControl().getDownsampler();
            });

    //------------------------------------------------------------------------
    // fenn_backend.RuntimeSim
    //------------------------------------------------------------------------
    pybind11::class_<Backend::RuntimeSim, Backend::Runtime>(m, "RuntimeSim")
        .def(pybind11::init<const std::vector<std::shared_ptr<const Frontend::Kernel>>&, 
             size_t, bool, bool, Compiler::RoundingMode, size_t, const std::vector<uint32_t>&>(),
             pybind11::arg("kernels"), pybind11::arg("num_devices"),
             pybind11::arg("use_dram_for_weights") = false, 
             pybind11::arg("keep_params_in_registers") = true,
             pybind11::arg("neuron_update_rounding_mode") = Compiler::RoundingMode::NEAREST,
             pybind11::arg("dma_buffer_size") = 512 * 1024,
             pybind11::arg("spike_inject_data") = std::vector<uint32_t>{})

        .def_property_readonly("slave_buffer_overflow", &Backend::RuntimeSim::getSlaveBufferOverflow)
        .def_property_readonly("saturation_count", &Backend::RuntimeSim::getSaturationCount);
}