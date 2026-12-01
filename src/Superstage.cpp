// VCV Rack sandbox for the Superstage Stages alt-firmware voice.
//
// Everything sound-related lives in dsp/superstage_engine.h. This file only
// emulates the Stages front end around it:
//   * 6 pots, 6 LED sliders, 6 tri-colour buttons, 6 x (CV, gate, out)
//   * controls and CVs sampled once per 8-sample block, smoothed with the
//     same one-pole coefficients as stages/cv_reader.cc
//   * engine runs at the Stages rate (31.25 kHz) and is resampled to Rack's
//     rate, so aliasing and timing match the hardware (menu toggle)
//   * outputs scaled like the Stages DAC: 1.0 = 8 V

#include "plugin.hpp"
#include "dsp/superstage_engine.h"

using namespace superstage;

static const char* const kChordNames[kNumChords] = {
	"Mono", "Major", "Minor", "Diminished", "Perfect 5th",
	"Cluster (m2 + tritone)", "Chromatic cluster",
};

static const char* waveText(float position) {
	if (position < 0.1f) return "saw+saw";
	if (position > 0.9f && position < 1.1f) return "saw+sq";
	return "sq+sq";
}

// Shows which chord zone the pot is in. The engine adds hysteresis on top,
// exactly as on hardware, so this is the "nominal" zone.
struct ChordQuantity : ParamQuantity {
	std::string getDisplayValueString() override {
		int i = (int) (getValue() * kNumChords);
		i = clamp(i, 0, kNumChords - 1);
		return kChordNames[i];
	}
};

// Shows the semitone step the tune knob is on (nominal; the engine adds
// hysteresis, as on hardware).
struct TuneQuantity : ParamQuantity {
	std::string getDisplayValueString() override {
		const float x = (getValue() - 0.5f) * 2.f * kTuneRange;
		const int st = clamp((int) std::round(x), -kTuneRange, kTuneRange);
		return string::f("%+d semitones", st);
	}
};

// Shows the high-pass cutoff, or "Off" below the bypass threshold.
struct HighPassQuantity : ParamQuantity {
	std::string getDisplayValueString() override {
		const float x = getValue();
		if (x < superstage::Engine::kHighPassOff)
			return "Off";
		const float hz = superstage::Engine::kHighPassMinHz *
			std::pow(2.f, x * superstage::Engine::kHighPassOctaves);
		return string::f("%.0f Hz", hz);
	}
};

struct Superstage : Module {
	enum ParamId {
		ENUMS(POT_PARAMS, 6),
		ENUMS(SLIDER_PARAMS, 6),
		ENUMS(BUTTON_PARAMS, 6),
		NUM_PARAMS
	};
	enum InputId {
		ENUMS(CV_INPUTS, 6),
		ENUMS(GATE_INPUTS, 6),
		NUM_INPUTS
	};
	enum OutputId {
		ENUMS(OUT_OUTPUTS, 6),
		NUM_OUTPUTS
	};
	enum LightId {
		ENUMS(BUTTON_LIGHTS, 6 * 2),  // green, red (both = yellow)
		ENUMS(SLIDER_LIGHTS, 6),
		NUM_LIGHTS
	};

	superstage::Engine engine;
	bool hardwareRate = true;
	std::vector<uint16_t> reverbBuffer = std::vector<uint16_t>(kReverbBufferSize);
	bool drift = true;

	// Front-end state (mirrors CvReader).
	float lpPot[6] = {};
	float lpSlider[6] = {};
	float lpCv[6] = {};
	float lpCv2[6] = {};
	bool frontEndPrimed = false;

	dsp::SchmittTrigger gateTriggers[6];
	bool gateRisingLatch[6] = {};
	dsp::BooleanTrigger buttonTriggers[6];
	bool buttonLatch[6] = {};

	float block[kNumChannels][kBlockSize] = {};
	size_t blockIndex = kBlockSize;
	float prevFrame[kNumChannels] = {};
	float curFrame[kNumChannels] = {};
	float resamplePhase = 0.f;
	float engineRate = 0.f;

	dsp::ClockDivider lightDivider;

	Superstage() {
		config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);

		// Top pots ("attenuators")
		configParam<TuneQuantity>(POT_PARAMS + 0, 0.f, 1.f, 0.5f, "Tune");
		configParam(POT_PARAMS + 1, 0.f, 1.f, 0.675f, "Filter envelope amount (bipolar)", "%", 0.f, 200.f, -100.f);
		configParam<ChordQuantity>(POT_PARAMS + 2, 0.f, 1.f, 0.5f / kNumChords, "Chord");
		configParam(POT_PARAMS + 3, 0.f, 1.f, 0.8f, "Mix (side saws)", "%", 0.f, 100.f);
		configParam(POT_PARAMS + 4, 0.f, 1.f, 0.7f, "Sustain", "%", 0.f, 100.f);
		configParam<HighPassQuantity>(POT_PARAMS + 5, 0.f, 1.f, 0.f, "High-pass cutoff");

		// Sliders (display shows the slider alone, without CV)
		configParam(SLIDER_PARAMS + 0, 0.f, 1.f, 0.5f, "Detune", "%", 0.f, 100.f);
		configParam(SLIDER_PARAMS + 1, 0.f, 1.f, 0.7f, "Cutoff", " Hz", 1024.f, 20.f);
		configParam(SLIDER_PARAMS + 2, 0.f, 1.f, 0.2f, "Resonance", "%", 0.f, 100.f);
		configParam(SLIDER_PARAMS + 3, 0.f, 1.f, 0.15f, "Attack", " s", 16384.f, 0.0005f);
		configParam(SLIDER_PARAMS + 4, 0.f, 1.f, 0.5f, "Decay / release", " s", 16384.f, 0.0005f);
		configParam(SLIDER_PARAMS + 5, 0.f, 1.f, 0.8f, "Volume", "%", 0.f, 100.f);

		configButton(BUTTON_PARAMS + 0, "Octave (cycles 0, +1, +2, -2, -1); hold: scale mode (key = note playing)");
		configButton(BUTTON_PARAMS + 1, "Filter slope (24 / 12 dB)");
		configButton(BUTTON_PARAMS + 2, "Wave (saw+saw / saw+square / square+square); hold: raw saws");
		configButton(BUTTON_PARAMS + 3, "Chord voicing (root, 1st inv, 2nd inv, open; LED shows chord)");
		configButton(BUTTON_PARAMS + 4, "Envelope loop");
		configButton(BUTTON_PARAMS + 5, "Chorus (off / slow / mid / fast / clear); hold: reverb on (room) / off, hold longer: hall");

		configInput(CV_INPUTS + 0, "V/oct");
		configInput(CV_INPUTS + 1, "Cutoff CV (adds to slider, 8 V = full range)");
		configInput(CV_INPUTS + 2, "Detune CV (adds to slider 1, 8 V = full range)");
		configInput(CV_INPUTS + 3, "Attack CV (adds to slider)");
		configInput(CV_INPUTS + 4, "Decay / release CV (adds to slider)");
		configInput(CV_INPUTS + 5, "Volume CV (adds to slider 6: an extra VCA, 8 V = full)");
		configInput(GATE_INPUTS + 0, "Gate (unpatched = drone)");
		configInput(GATE_INPUTS + 1, "Accent (high at note-on: more filter env and level)");
		configInput(GATE_INPUTS + 2, "Pump (kick trigger ducks the envelope; recovers in tempo with the kicks)");
		configInput(GATE_INPUTS + 3, "Inversion (trigger steps the voicing: root, 1st, 2nd, open)");
		configInput(GATE_INPUTS + 4, "Pitch hold (patched: V/oct is sampled on each trigger)");
		configInput(GATE_INPUTS + 5, "Legato (high = glide, no retrigger)");

		configOutput(OUT_OUTPUTS + 0, "Mono (mult of L + R)");
		configOutput(OUT_OUTPUTS + 1, "Pitch (V/oct of the root, 0 V = C2)");
		configOutput(OUT_OUTPUTS + 2, "End of envelope (5 V trigger)");
		configOutput(OUT_OUTPUTS + 3, "Envelope (0-8 V)");
		configOutput(OUT_OUTPUTS + 4, "Left");
		configOutput(OUT_OUTPUTS + 5, "Right");

		lightDivider.setDivision(64);
		engine.Init(kHardwareSampleRate, random::u32());
		engine.set_reverb_buffer(reverbBuffer.data());
		engineRate = kHardwareSampleRate;
	}

	void onReset() override {
		PersistentState s = engine.state();
		s.octave_index = kCentreOctave;
		s.filter_mode = FILTER_24DB;
		s.chorus_mode = CHORUS_SLOW;
		s.wave = WAVE_SAW;
		engine.set_state(s);
		frontEndPrimed = false;
	}

	void renderBlock() {
		Controls c;
		for (int i = 0; i < 6; i++) {
			const float pot = params[POT_PARAMS + i].getValue();
			const float slider = params[SLIDER_PARAMS + i].getValue();
			const float cv = inputs[CV_INPUTS + i].getVoltage() / 8.f;
			if (!frontEndPrimed) {
				lpPot[i] = pot;
				lpSlider[i] = slider;
				lpCv[i] = lpCv2[i] = cv;
			}
			// Coefficients from stages/cv_reader.cc
			lpPot[i] += (pot - lpPot[i]) * 0.1f;
			lpSlider[i] += (slider - lpSlider[i]) * 0.025f;
			lpCv[i] += (cv - lpCv[i]) * 0.7f;
			lpCv2[i] += (lpCv[i] - lpCv2[i]) * 0.7f;

			c.pot[i] = lpPot[i];
			c.slider[i] = lpSlider[i];
			c.cv[i] = clamp(lpCv2[i], -1.f, 1.999995f);
			c.gate_patched[i] = inputs[GATE_INPUTS + i].isConnected();
			c.gate_high[i] = c.gate_patched[i] && gateTriggers[i].isHigh();
			c.gate_rising[i] = c.gate_patched[i] && gateRisingLatch[i];
			c.button_pressed[i] = buttonLatch[i];
			c.button_held[i] = params[BUTTON_PARAMS + i].getValue() > 0.f;
			gateRisingLatch[i] = false;
			buttonLatch[i] = false;
		}
		frontEndPrimed = true;
		engine.set_drift(drift);
		engine.Process(c, block);
	}

	void advanceFrame() {
		if (blockIndex >= kBlockSize) {
			renderBlock();
			blockIndex = 0;
		}
		for (size_t ch = 0; ch < kNumChannels; ch++) {
			prevFrame[ch] = curFrame[ch];
			curFrame[ch] = block[ch][blockIndex];
		}
		blockIndex++;
	}

	void process(const ProcessArgs& args) override {
		const float targetRate = hardwareRate ? kHardwareSampleRate : args.sampleRate;
		if (targetRate != engineRate) {
			engineRate = targetRate;
			engine.SetSampleRate(engineRate);
			resamplePhase = 0.f;
		}

		// Latch edges at Rack's rate so short triggers are never missed.
		for (int i = 0; i < 6; i++) {
			if (gateTriggers[i].process(inputs[GATE_INPUTS + i].getVoltage(), 0.1f, 1.f))
				gateRisingLatch[i] = true;
			if (buttonTriggers[i].process(params[BUTTON_PARAMS + i].getValue() > 0.f))
				buttonLatch[i] = true;
		}

		float frame[kNumChannels];
		if (hardwareRate) {
			// Linear-interpolating resampler from 31.25 kHz to Rack's rate.
			resamplePhase += engineRate * args.sampleTime;
			while (resamplePhase >= 1.f) {
				resamplePhase -= 1.f;
				advanceFrame();
			}
			for (size_t ch = 0; ch < kNumChannels; ch++)
				frame[ch] = prevFrame[ch] + (curFrame[ch] - prevFrame[ch]) * resamplePhase;
		}
		else {
			advanceFrame();
			for (size_t ch = 0; ch < kNumChannels; ch++)
				frame[ch] = curFrame[ch];
		}

		for (int i = 0; i < 6; i++)
			outputs[OUT_OUTPUTS + i].setVoltage(clamp(frame[i] * 8.f, -10.f, 10.f));

		if (lightDivider.process()) {
			for (int i = 0; i < 6; i++) {
				const uint8_t color = engine.button_led(i);
				lights[BUTTON_LIGHTS + 2 * i + 0].setBrightness(
					(color == LED_GREEN || color == LED_YELLOW) ? 1.f : 0.f);
				lights[BUTTON_LIGHTS + 2 * i + 1].setBrightness(
					(color == LED_RED || color == LED_YELLOW) ? 1.f : 0.f);
				lights[SLIDER_LIGHTS + i].setBrightness(engine.slider_led(i) ? 1.f : 0.f);
			}
		}
	}

	json_t* dataToJson() override {
		json_t* root = json_object();
		const PersistentState& s = engine.state();
		json_object_set_new(root, "hardwareRate", json_boolean(hardwareRate));
		json_object_set_new(root, "rawSaws", json_boolean(engine.raw_saws()));
		json_object_set_new(root, "reverb", json_integer(engine.reverb()));
		json_object_set_new(root, "drift", json_boolean(drift));
		json_object_set_new(root, "octave", json_integer(s.octave_index));
		json_object_set_new(root, "filterMode", json_integer(s.filter_mode));
		json_object_set_new(root, "chorusMode", json_integer(s.chorus_mode));
		json_object_set_new(root, "wave", json_integer(s.wave));
		json_t* amounts = json_array();
		for (int i = 0; i < 6; i++) json_array_append_new(amounts, json_real(engine.cv_amount(i)));
		json_object_set_new(root, "cvAmounts", amounts);
		return root;
	}

	void dataFromJson(json_t* root) override {
		json_t* j;
		if ((j = json_object_get(root, "hardwareRate"))) hardwareRate = json_boolean_value(j);
		if ((j = json_object_get(root, "rawSaws"))) engine.set_raw_saws(json_boolean_value(j));
		if ((j = json_object_get(root, "reverb"))) engine.set_reverb(json_integer_value(j));
		if ((j = json_object_get(root, "drift"))) drift = json_boolean_value(j);
		PersistentState s = engine.state();
		if ((j = json_object_get(root, "octave"))) s.octave_index = json_integer_value(j);
		if ((j = json_object_get(root, "filterMode"))) s.filter_mode = json_integer_value(j);
		if ((j = json_object_get(root, "chorusMode"))) s.chorus_mode = json_integer_value(j);
		if ((j = json_object_get(root, "wave"))) s.wave = json_integer_value(j);
		engine.set_state(s);
		if ((j = json_object_get(root, "cvAmounts"))) {
			for (int i = 0; i < 6 && i < (int) json_array_size(j); i++)
				engine.set_cv_amount(i, json_number_value(json_array_get(j, i)));
		}
	}
};

// ---------------------------------------------------------------------------
// Panel
// ---------------------------------------------------------------------------

static const float kColX[6] = {7.62f, 18.796f, 29.972f, 41.148f, 52.324f, 63.5f};
static const float kKnobY = 18.f;
static const float kButtonY = 29.f;
static const float kSliderY = 52.5f;
static const float kCvY = 81.f;
static const float kGateY = 94.f;
static const float kOutY = 107.f;

// Labels are drawn with NanoVG because Rack's SVG renderer ignores <text>.
struct PanelLabels : TransparentWidget {
	Superstage* module = nullptr;

	void text(NVGcontext* vg, float xMm, float yMm, const char* s, float size, NVGcolor color) {
		Vec p = mm2px(Vec(xMm, yMm));
		nvgFillColor(vg, color);
		nvgFontSize(vg, size);
		nvgText(vg, p.x, p.y, s, NULL);
	}

	void draw(const DrawArgs& args) override {
		std::shared_ptr<window::Font> font =
			APP->window->loadFont(asset::system("res/fonts/DejaVuSans.ttf"));
		if (!font)
			return;
		NVGcontext* vg = args.vg;
		nvgFontFaceId(vg, font->handle);
		nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		const NVGcolor ink = nvgRGB(0x2a, 0x2c, 0x2e);
		const NVGcolor soft = nvgRGB(0x60, 0x63, 0x66);
		const NVGcolor light = nvgRGB(0xf2, 0xf2, 0xee);

		nvgTextLetterSpacing(vg, 1.5f);
		text(vg, 35.56f, 6.2f, "SUPERSTAGE", 9.f, ink);
		nvgTextLetterSpacing(vg, 0.f);

		static const char* const knobs[6] = {"TUNE", "ENV \xc2\xb1", "CHORD", "MIX", "SUSTAIN", "HP"};
		static const char* const buttons[6] = {"OCTAVE", "24/12", "SAW/SQ", "VOICING", "LOOP", "CHORUS"};
		static const char* const sliders[6] = {"DETUNE", "CUTOFF", "RESO", "ATTACK", "DEC/REL", "VOLUME"};
		static const char* const cvs[6] = {"V/OCT", "CUTOFF", "DETUNE", "ATTACK", "DEC/REL", "VCA"};
		static const char* const outs[6] = {"MULT", "PITCH", "EOE", "ENV", "LEFT", "RIGHT"};
		static const char* const gates[6] = {"GATE", "ACCENT", "PUMP", "INVERT", "HOLD", "LEGATO"};
		for (int i = 0; i < 6; i++) {
			const float x = kColX[i];
			text(vg, x, 11.6f, knobs[i], 5.2f, ink);
			text(vg, x, 34.9f, buttons[i], 4.6f, soft);
			text(vg, x, 68.4f, sliders[i], 5.2f, ink);
			text(vg, x, kCvY + 6.0f, cvs[i], 4.6f, ink);
			text(vg, x, kGateY + 6.0f, gates[i], 4.6f, ink);
			text(vg, x, kOutY + 6.0f, outs[i], 4.6f, light);
		}

		// Sandbox-only status line (the hardware just has the LEDs).
		if (module) {
			const PersistentState& s = module->engine.state();
			static const char* const chorus[kNumChorusModes] = {"off", "slow", "mid", "fast", "clear"};
			// Scale mode: "<key> <scale>: <chord playing>", else chord + tune.
			std::string chordText;
			const int scale = module->engine.scale();
			if (scale >= 0) {
				static const char* const suffix[4] = {"", "m", "dim", "aug"};
				const int key = ((module->engine.key() % 12) + 12) % 12;
				const int root = (((int) std::round(module->engine.pitch())) % 12 + 12) % 12;
				chordText = module->engine.scale_triads()
					? string::f("%s %s: %s%s", kNoteNames[key], kScaleNames[scale],
						kNoteNames[root], suffix[module->engine.quality()])
					: string::f("%s %s: %s %s", kNoteNames[key], kScaleNames[scale],
						kChordNames[module->engine.chord()], kNoteNames[root]);
			}
			else {
				chordText = string::f("%s %+d st", kChordNames[module->engine.chord()],
					module->engine.tune());
			}
			static const char* const reverb[3] = {"", "  |  room", "  |  hall"};
			std::string status = string::f("%s  |  oct %+d  |  %s%s  |  %s  |  ch %s%s%s%s",
				chordText.c_str(),
				module->engine.octave(),
				waveText(module->engine.wave_position()),
				module->engine.raw_saws() ? " raw" : "",
				s.filter_mode == FILTER_24DB ? "24 dB" : "12 dB",
				chorus[s.chorus_mode % kNumChorusModes],
				module->engine.loop() ? "  |  loop" : "",
				reverb[module->engine.reverb() % 3],
				module->hardwareRate ? "" : "  |  native");
			text(vg, 35.56f, 120.2f, status.c_str(), 4.4f, soft);
		}
	}
};

struct SuperstageWidget : ModuleWidget {
	SuperstageWidget(Superstage* module) {
		setModule(module);
		setPanel(createPanel(asset::plugin(pluginInstance, "res/Superstage.svg")));

		addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
		addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

		PanelLabels* labels = createWidget<PanelLabels>(Vec(0, 0));
		labels->box.size = box.size;
		labels->module = module;
		addChild(labels);

		for (int i = 0; i < 6; i++) {
			const float x = kColX[i];
			addParam(createParamCentered<RoundSmallBlackKnob>(
				mm2px(Vec(x, kKnobY)), module, Superstage::POT_PARAMS + i));
			addParam(createLightParamCentered<VCVLightBezel<GreenRedLight>>(
				mm2px(Vec(x, kButtonY)), module, Superstage::BUTTON_PARAMS + i,
				Superstage::BUTTON_LIGHTS + 2 * i));
			addParam(createLightParamCentered<VCVLightSlider<GreenLight>>(
				mm2px(Vec(x, kSliderY)), module, Superstage::SLIDER_PARAMS + i,
				Superstage::SLIDER_LIGHTS + i));
			addInput(createInputCentered<PJ301MPort>(
				mm2px(Vec(x, kCvY)), module, Superstage::CV_INPUTS + i));
			addInput(createInputCentered<PJ301MPort>(
				mm2px(Vec(x, kGateY)), module, Superstage::GATE_INPUTS + i));
			addOutput(createOutputCentered<PJ301MPort>(
				mm2px(Vec(x, kOutY)), module, Superstage::OUT_OUTPUTS + i));
		}
	}

	void appendContextMenu(Menu* menu) override {
		Superstage* module = getModule<Superstage>();
		menu->addChild(new MenuSeparator);
		menu->addChild(createMenuLabel("Sandbox"));
		menu->addChild(createBoolPtrMenuItem("Run at Stages rate (31.25 kHz)", "", &module->hardwareRate));
		menu->addChild(createBoolMenuItem("Raw saws (aliasing, JP-style; long-press button 3)", "",
			[=]() { return module->engine.raw_saws(); },
			[=](bool on) { module->engine.set_raw_saws(on); }));
		menu->addChild(createMenuItem("Reset CV amounts (hold button + move slider)", "",
			[=]() { for (int i = 1; i < 6; i++) module->engine.set_cv_amount(i, 1.f); }));
		menu->addChild(createIndexSubmenuItem("Reverb (long-press button 6)", {"Off", "Room", "Hall"},
			[=]() { return (size_t) module->engine.reverb(); },
			[=](size_t i) { module->engine.set_reverb(i); }));
		menu->addChild(createBoolPtrMenuItem("Detune drift (always on in the firmware)", "", &module->drift));
		menu->addChild(createIndexSubmenuItem("Octave", {"-2", "-1", "0", "+1", "+2"},
			[=]() { return (size_t) module->engine.state().octave_index; },
			[=](size_t i) {
				PersistentState s = module->engine.state();
				s.octave_index = i;
				module->engine.set_state(s);
			}));
		menu->addChild(createIndexSubmenuItem("Filter slope", {"24 dB", "12 dB"},
			[=]() { return (size_t) module->engine.state().filter_mode; },
			[=](size_t i) {
				PersistentState s = module->engine.state();
				s.filter_mode = i;
				module->engine.set_state(s);
			}));
		menu->addChild(createIndexSubmenuItem("Wave", {"Saw + saw", "Saw + square", "Square + square"},
			[=]() { return (size_t) module->engine.state().wave; },
			[=](size_t i) {
				PersistentState s = module->engine.state();
				s.wave = i;
				module->engine.set_state(s);
			}));
		menu->addChild(createIndexSubmenuItem("Chorus", {"Off", "Super Chorus Slow", "Super Chorus Mid", "Super Chorus Fast", "Super Chorus Clear"},
			[=]() { return (size_t) module->engine.state().chorus_mode; },
			[=](size_t i) {
				PersistentState s = module->engine.state();
				s.chorus_mode = i;
				module->engine.set_state(s);
			}));
	}
};

Model* modelSuperstage = createModel<Superstage, SuperstageWidget>("Superstage");
