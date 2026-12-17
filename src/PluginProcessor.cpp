#define INIT_CLASS_IID
#include "PluginProcessor.h"
#include <cstring>
#include <algorithm>

namespace LanreAdagba {

AudioEditorVST3::AudioEditorVST3() {
    // Set default parameter values
    m_paramValues[kParamDeclickEnable] = 0.0f;       // Disabled
    m_paramValues[kParamDeclickSensitivity] = 0.5f;
    m_paramValues[kParamHumEnable] = 0.0f;           // Disabled
    m_paramValues[kParamHumReduction] = 0.8f;
    m_paramValues[kParamWienerEnable] = 0.0f;        // Disabled
    m_paramValues[kParamWienerAmount] = 0.8f;
    m_paramValues[kParamDeesserEnable] = 0.0f;       // Disabled
    m_paramValues[kParamDeesserFreq] = 0.5f;         // 6000 Hz
    m_paramValues[kParamDeesserThreshold] = 0.66f;   // -20 dB
    m_paramValues[kParamGateEnable] = 0.0f;          // Disabled
    m_paramValues[kParamGateThreshold] = 0.4375f;    // -45 dB
    m_paramValues[kParamCompressorEnable] = 0.0f;    // Disabled
    m_paramValues[kParamCompressorThreshold] = 0.7f; // -18 dB
    m_paramValues[kParamCompressorRatio] = 0.222f;   // 3.0 ratio
    m_paramValues[kParamLimiterEnable] = 0.0f;       // Disabled
    m_paramValues[kParamLimiterThreshold] = 0.958f;  // -1.0 dB

    updateDspSettingsFromParams();
}

// --- FUnknown Interface ---

Steinberg::tresult PLUGIN_API AudioEditorVST3::queryInterface(const Steinberg::TUID _iid, void** obj) {
    if (!obj) return Steinberg::kInvalidArgument;

    // Check Steinberg::Vst::IComponent
    if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IComponent::iid)) {
        addRef();
        *obj = static_cast<Steinberg::Vst::IComponent*>(this);
        return Steinberg::kResultOk;
    }
    // Check Steinberg::Vst::IAudioProcessor
    if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IAudioProcessor::iid)) {
        addRef();
        *obj = static_cast<Steinberg::Vst::IAudioProcessor*>(this);
        return Steinberg::kResultOk;
    }
    // Check FUnknown
    if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid)) {
        addRef();
        *obj = static_cast<Steinberg::Vst::IComponent*>(this); // Default to first interface
        return Steinberg::kResultOk;
    }

    *obj = nullptr;
    return Steinberg::kNoInterface;
}

Steinberg::uint32 PLUGIN_API AudioEditorVST3::addRef() {
    return ++m_refCount;
}

Steinberg::uint32 PLUGIN_API AudioEditorVST3::release() {
    Steinberg::uint32 count = --m_refCount;
    if (count == 0) {
        delete this;
        return 0;
    }
    return count;
}

// --- IPluginBase Interface ---

Steinberg::tresult PLUGIN_API AudioEditorVST3::initialize(Steinberg::FUnknown* /*context*/) {
    m_dsp.initialize(44100, 2); // Default setup
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::terminate() {
    return Steinberg::kResultOk;
}

// --- IComponent Interface ---

Steinberg::tresult PLUGIN_API AudioEditorVST3::getControllerClassId(Steinberg::TUID classId) {
    // We use single-component structure where the processor also handles edit controller
    memset(classId, 0, sizeof(Steinberg::TUID));
    return Steinberg::kNoInterface;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::setIoMode(Steinberg::Vst::IoMode /*mode*/) {
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::getBusCount(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection /*dir*/) {
    if (type == Steinberg::Vst::MediaTypes::kAudio) {
        return 1; // 1 Main Input Bus, 1 Main Output Bus
    }
    return 0;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::getBusInfo(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection dir, Steinberg::int32 index, Steinberg::Vst::BusInfo& bus) {
    if (type != Steinberg::Vst::MediaTypes::kAudio || index != 0) return Steinberg::kInvalidArgument;

    bus.mediaType = Steinberg::Vst::MediaTypes::kAudio;
    bus.direction = dir;
    bus.channelCount = 2; // Stereo
    bus.busType = Steinberg::Vst::BusTypes::kMain;
    bus.flags = Steinberg::Vst::BusInfo::kDefaultActive;
    
    if (dir == Steinberg::Vst::BusDirections::kInput) {
        #ifdef _MSC_VER
        wcscpy_s(reinterpret_cast<wchar_t*>(bus.name), 128, L"Stereo Input");
        #else
        wcscpy(reinterpret_cast<wchar_t*>(bus.name), L"Stereo Input");
        #endif
    } else {
        #ifdef _MSC_VER
        wcscpy_s(reinterpret_cast<wchar_t*>(bus.name), 128, L"Stereo Output");
        #else
        wcscpy(reinterpret_cast<wchar_t*>(bus.name), L"Stereo Output");
        #endif
    }
    
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::getRoutingInfo(Steinberg::Vst::RoutingInfo& /*inInfo*/, Steinberg::Vst::RoutingInfo& /*outInfo*/) {
    return Steinberg::kNotImplemented;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::activateBus(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection /*dir*/, Steinberg::int32 index, Steinberg::TBool /*state*/) {
    if (type != Steinberg::Vst::MediaTypes::kAudio || index != 0) return Steinberg::kInvalidArgument;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::setActive(Steinberg::TBool state) {
    m_isActive = (state != 0);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::setState(Steinberg::IBStream* state) {
    if (!state) return Steinberg::kInvalidArgument;
    
    // Read the parameter values back from the host stream
    Steinberg::int32 bytesRead = 0;
    state->read(m_paramValues, sizeof(m_paramValues), &bytesRead);
    if (bytesRead == sizeof(m_paramValues)) {
        updateDspSettingsFromParams();
        return Steinberg::kResultOk;
    }
    return Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::getState(Steinberg::IBStream* state) {
    if (!state) return Steinberg::kInvalidArgument;

    // Write parameter state into stream
    Steinberg::int32 bytesWritten = 0;
    state->write(m_paramValues, sizeof(m_paramValues), &bytesWritten);
    if (bytesWritten == sizeof(m_paramValues)) {
        return Steinberg::kResultOk;
    }
    return Steinberg::kResultFalse;
}

// --- IAudioProcessor Interface ---

Steinberg::tresult PLUGIN_API AudioEditorVST3::setBusArrangements(Steinberg::Vst::SpeakerArrangement* inputs, Steinberg::int32 numIns,
                                                                 Steinberg::Vst::SpeakerArrangement* outputs, Steinberg::int32 numOuts) {
    if (numIns != 1 || numOuts != 1) return Steinberg::kInvalidArgument;
    
    m_inputArrangement = inputs[0];
    m_outputArrangement = outputs[0];
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::getBusArrangement(Steinberg::Vst::BusDirection dir, Steinberg::int32 index, Steinberg::Vst::SpeakerArrangement& arr) {
    if (index != 0) return Steinberg::kInvalidArgument;
    if (dir == Steinberg::Vst::BusDirections::kInput) {
        arr = m_inputArrangement;
    } else {
        arr = m_outputArrangement;
    }
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::canProcessSampleSize(Steinberg::int32 symbolicSampleSize) {
    if (symbolicSampleSize == Steinberg::Vst::SymbolicSampleSizes::kSample32) {
        return Steinberg::kResultOk; // 32-bit float supported
    }
    return Steinberg::kResultFalse;
}

Steinberg::uint32 PLUGIN_API AudioEditorVST3::getLatencySamples() {
    return 0; // Low-latency online processing
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::setupProcessing(Steinberg::Vst::ProcessSetup& setup) {
    m_processSetup = setup;
    m_dsp.initialize(setup.sampleRate, 2);
    m_dsp.updateSettings(m_settings);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::setProcessing(Steinberg::TBool state) {
    m_isProcessing = (state != 0);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API AudioEditorVST3::process(Steinberg::Vst::ProcessData& data) {
    // Process parameter changes
    if (data.inputParameterChanges) {
        Steinberg::int32 numChanges = data.inputParameterChanges->getParameterCount();
        for (Steinberg::int32 i = 0; i < numChanges; ++i) {
            if (auto* queue = data.inputParameterChanges->getParameterData(i)) {
                Steinberg::int32 valuePoints = queue->getPointCount();
                if (valuePoints > 0) {
                    Steinberg::int32 sampleOffset = 0;
                    Steinberg::Vst::ParamValue val = 0.0;
                    if (queue->getPoint(valuePoints - 1, sampleOffset, val) == Steinberg::kResultOk) {
                        Steinberg::uint32 id = queue->getParameterId();
                        if (id < kNumParameters) {
                            m_paramValues[id] = static_cast<float>(val);
                        }
                    }
                }
            }
        }
        updateDspSettingsFromParams();
    }

    if (data.numSamples == 0 || data.numInputs == 0 || data.numOutputs == 0) {
        return Steinberg::kResultOk;
    }

    // Interleave input, run through DSP, and de-interleave to output
    float* inL = data.inputs[0].channelBuffers32[0];
    float* inR = (data.inputs[0].numChannels > 1) ? data.inputs[0].channelBuffers32[1] : inL;
    float* outL = data.outputs[0].channelBuffers32[0];
    float* outR = (data.outputs[0].numChannels > 1) ? data.outputs[0].channelBuffers32[1] : outL;

    m_interleavedBuffer.resize(data.numSamples * 2);
    for (int i = 0; i < data.numSamples; ++i) {
        m_interleavedBuffer[i * 2] = inL[i];
        m_interleavedBuffer[i * 2 + 1] = inR[i];
    }

    std::vector<float> outInterleaved(data.numSamples * 2);
    m_dsp.process(m_interleavedBuffer.data(), outInterleaved.data(), data.numSamples);

    for (int i = 0; i < data.numSamples; ++i) {
        outL[i] = outInterleaved[i * 2];
        if (data.outputs[0].numChannels > 1) {
            outR[i] = outInterleaved[i * 2 + 1];
        }
    }

    return Steinberg::kResultOk;
}

Steinberg::uint32 PLUGIN_API AudioEditorVST3::getTailSamples() {
    return 0;
}

void AudioEditorVST3::updateDspSettingsFromParams() {
    m_settings.declick_enabled = (m_paramValues[kParamDeclickEnable] > 0.5f);
    m_settings.declick_sensitivity = m_paramValues[kParamDeclickSensitivity];
    
    m_settings.hum_reduction_enabled = (m_paramValues[kParamHumEnable] > 0.5f);
    m_settings.hum_reduction_amount = m_paramValues[kParamHumReduction];
    
    m_settings.wiener_denoise_enabled = (m_paramValues[kParamWienerEnable] > 0.5f);
    m_settings.wiener_reduction_amount = m_paramValues[kParamWienerAmount];
    
    m_settings.deesser_enabled = (m_paramValues[kParamDeesserEnable] > 0.5f);
    // Map De-esser freq from 0.0-1.0 to 3000-9000 Hz
    m_settings.deesser_frequency = 3000.0f + m_paramValues[kParamDeesserFreq] * 6000.0f;
    // Map De-esser threshold from 0.0-1.0 to -60 to 0 dB
    m_settings.deesser_threshold_db = -60.0f + m_paramValues[kParamDeesserThreshold] * 60.0f;
    
    m_settings.gate_enabled = (m_paramValues[kParamGateEnable] > 0.5f);
    // Map Gate threshold from 0.0-1.0 to -80 to 0 dB
    m_settings.gate_threshold_db = -80.0f + m_paramValues[kParamGateThreshold] * 80.0f;
    
    m_settings.compressor_enabled = (m_paramValues[kParamCompressorEnable] > 0.5f);
    // Map Compressor threshold from 0.0-1.0 to -60 to 0 dB
    m_settings.compressor_threshold_db = -60.0f + m_paramValues[kParamCompressorThreshold] * 60.0f;
    // Map Compressor ratio from 0.0-1.0 to 1.0 to 10.0
    m_settings.compressor_ratio = 1.0f + m_paramValues[kParamCompressorRatio] * 9.0f;
    
    m_settings.limiter_enabled = (m_paramValues[kParamLimiterEnable] > 0.5f);
    // Map Limiter threshold from 0.0-1.0 to -24 to 0 dB
    m_settings.limiter_threshold_db = -24.0f + m_paramValues[kParamLimiterThreshold] * 24.0f;

    m_dsp.updateSettings(m_settings);
}

} // namespace LanreAdagba

// --- VST3 Factory COM registration implementation ---

class PluginFactoryImpl : public Steinberg::IPluginFactory {
public:
    // FUnknown
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::IPluginFactory::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid)) {
            *obj = static_cast<Steinberg::IPluginFactory*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }

    Steinberg::tresult PLUGIN_API getFactoryInfo(Steinberg::PFactoryInfo* info) override {
        if (!info) return Steinberg::kInvalidArgument;
        strncpy(info->vendor, "LanreAdagba", sizeof(info->vendor));
        strncpy(info->email, "support@lanreadagba.com", sizeof(info->email));
        strncpy(info->url, "https://www.lanreadagba.com", sizeof(info->url));
        info->flags = Steinberg::PFactoryInfo::kNoFlags;
        return Steinberg::kResultOk;
    }
    
    Steinberg::tresult PLUGIN_API countClasses() override {
        return 1;
    }
    
    Steinberg::tresult PLUGIN_API getClassInfo(Steinberg::int32 index, Steinberg::PClassInfo* info) override {
        if (index != 0 || !info) return Steinberg::kInvalidArgument;
        memcpy(info->cid, LanreAdagba::kPluginUID, sizeof(Steinberg::TUID));
        info->cardinality = Steinberg::PClassInfo::kManyInstances;
        strncpy(info->category, "Audio Effect", sizeof(info->category));
        strncpy(info->name, "LanreAdagba Audio Editor", sizeof(info->name));
        return Steinberg::kResultOk;
    }
    
    Steinberg::tresult PLUGIN_API createInstance(Steinberg::FIDString cid, Steinberg::FIDString _iid, void** obj) override {
        if (!cid || !obj) return Steinberg::kInvalidArgument;
        
        Steinberg::FUID classId;
        classId.fromString(cid);
        if (classId != LanreAdagba::kPluginUID) return Steinberg::kInvalidArgument;

        LanreAdagba::AudioEditorVST3* plugin = new LanreAdagba::AudioEditorVST3();
        return plugin->queryInterface(_iid, obj);
    }
};

static PluginFactoryImpl g_factory;

extern "C" __declspec(dllexport) Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory() {
    return &g_factory;
}
