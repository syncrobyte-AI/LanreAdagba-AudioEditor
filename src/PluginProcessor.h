#pragma once

#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/base/ibstream.h"
#include "DSPProcessor.h"
#include <vector>
#include <atomic>

namespace LanreAdagba {

// VST3 Plugin UID
// E5A86D9D-FBC0-4C9D-A3D8-7212D556C42E
static const Steinberg::FUID kPluginUID(0xE5A86D9D, 0xFBC04C9D, 0xA3D87212, 0xD556C42E);

class AudioEditorVST3 : public Steinberg::Vst::IComponent,
                        public Steinberg::Vst::IAudioProcessor
{
public:
    AudioEditorVST3();
    virtual ~AudioEditorVST3() = default;

    // --- FUnknown Interface ---
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override;
    Steinberg::uint32 PLUGIN_API addRef() override;
    Steinberg::uint32 PLUGIN_API release() override;

    // --- IPluginBase Interface ---
    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown* context) override;
    Steinberg::tresult PLUGIN_API terminate() override;

    // --- IComponent Interface ---
    Steinberg::tresult PLUGIN_API getControllerClassId(Steinberg::TUID classId) override;
    Steinberg::tresult PLUGIN_API setIoMode(Steinberg::Vst::IoMode mode) override;
    Steinberg::tresult PLUGIN_API getBusCount(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection dir) override;
    Steinberg::tresult PLUGIN_API getBusInfo(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection dir, Steinberg::int32 index, Steinberg::Vst::BusInfo& bus) override;
    Steinberg::tresult PLUGIN_API getRoutingInfo(Steinberg::Vst::RoutingInfo& inInfo, Steinberg::Vst::RoutingInfo& outInfo) override;
    Steinberg::tresult PLUGIN_API activateBus(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection dir, Steinberg::int32 index, Steinberg::TBool state) override;
    Steinberg::tresult PLUGIN_API setActive(Steinberg::TBool state) override;
    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream* state) override;
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream* state) override;

    // --- IAudioProcessor Interface ---
    Steinberg::tresult PLUGIN_API setBusArrangements(Steinberg::Vst::SpeakerArrangement* inputs, Steinberg::int32 numIns,
                                                     Steinberg::Vst::SpeakerArrangement* outputs, Steinberg::int32 numOuts) override;
    Steinberg::tresult PLUGIN_API getBusArrangement(Steinberg::Vst::BusDirection dir, Steinberg::int32 index, Steinberg::Vst::SpeakerArrangement& arr) override;
    Steinberg::tresult PLUGIN_API canProcessSampleSize(Steinberg::int32 symbolicSampleSize) override;
    Steinberg::uint32 PLUGIN_API getLatencySamples() override;
    Steinberg::tresult PLUGIN_API setupProcessing(Steinberg::Vst::ProcessSetup& setup) override;
    Steinberg::tresult PLUGIN_API setProcessing(Steinberg::TBool state) override;
    Steinberg::tresult PLUGIN_API process(Steinberg::Vst::ProcessData& data) override;
    Steinberg::uint32 PLUGIN_API getTailSamples() override;

    // --- Parameter IDs ---
    enum ParameterIds {
        kParamDeclickEnable = 0,
        kParamDeclickSensitivity,
        kParamHumEnable,
        kParamHumReduction,
        kParamWienerEnable,
        kParamWienerAmount,
        kParamDeesserEnable,
        kParamDeesserFreq,
        kParamDeesserThreshold,
        kParamGateEnable,
        kParamGateThreshold,
        kParamCompressorEnable,
        kParamCompressorThreshold,
        kParamCompressorRatio,
        kParamLimiterEnable,
        kParamLimiterThreshold,
        
        kNumParameters
    };

    // Helper to get parameters inside the test harness
    float getParamValue(int paramId) const {
        if (paramId >= 0 && paramId < kNumParameters) {
            return m_paramValues[paramId];
        }
        return 0.0f;
    }

    void setParamValue(int paramId, float value) {
        if (paramId >= 0 && paramId < kNumParameters) {
            m_paramValues[paramId] = value;
            updateDspSettingsFromParams();
        }
    }

    const DSPSettings& getDspSettings() const { return m_settings; }

private:
    void updateDspSettingsFromParams();

    std::atomic<Steinberg::uint32> m_refCount{1};
    DSPProcessor m_dsp;
    DSPSettings m_settings;
    float m_paramValues[kNumParameters];
    
    // Audio Bus routing parameters
    Steinberg::Vst::SpeakerArrangement m_inputArrangement = Steinberg::Vst::SpeakerArr::kStereo;
    Steinberg::Vst::SpeakerArrangement m_outputArrangement = Steinberg::Vst::SpeakerArr::kStereo;
    Steinberg::Vst::ProcessSetup m_processSetup;
    bool m_isActive = false;
    bool m_isProcessing = false;

    // Temp scratch buffers for de-interleaving during plugin processing block
    std::vector<float> m_deinterleavedInput[2];
    std::vector<float> m_deinterleavedOutput[2];
    std::vector<float> m_interleavedBuffer;
};

} // namespace LanreAdagba
