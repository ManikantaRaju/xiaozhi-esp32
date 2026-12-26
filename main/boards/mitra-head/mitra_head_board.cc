// Mitra head board: ESP32-S3 (N16R8 CAM board) on the soldered head board. Voice via Xiaozhi; the MCP tools below
// let the AI make the motion board draw (link protocol v2 over UART1, see mitra_motion.h). The RoboSketch app
// connects over BLE (mitra_app_link.h) and draws through the same link. The screen shows eyes that follow what
// Mitra is doing (mitra_eyes.h).
#include "wifi_board.h"
#include "display/lcd_display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"
#include "led/single_led.h"
#include "mitra_audio_codec.h"
#include "mitra_motion.h"
#include "mitra_app_link.h"
#include "mitra_eyes.h"
#include "mitra_discover.h"
#include "mitra_camera.h"

#include <esp_log.h>
#include <esp_system.h>
#include "mitra_diag.h"
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <driver/spi_common.h>

#define TAG "MitraHeadBoard"

class MitraHeadBoard : public WifiBoard {
private:
    Button boot_button_;
    LcdDisplay* display_ = nullptr;

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_SPI_MOSI_PIN;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_SPI_SCK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeLcdDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_SPI_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = DISPLAY_SPI_MODE;
        io_config.pclk_hz = DISPLAY_SPI_HZ;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));
        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        display_ = new MitraEyesDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y,
                                     DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
    }

    // ---------------- MCP tools: the AI makes Mitra draw ----------------
    static ToolResult StartJob(std::vector<std::string> lines, const std::string& what, const std::string& say) {
        auto& m = MitraMotion::Get();
        std::string busy = m.Submit(std::move(lines), what);
        // busy is a normal answer, not a tool error: the server wraps errors in its own text (it was Chinese and turned
        // the whole conversation Chinese, 2026-11-28) and the LLM handles a plain sentence better
        if (!busy.empty()) return std::string("Not started: I am still drawing (" + busy + "). Ask the child to wait a moment.");
        // 2026-12-24: with only "Writing MITRA now." gemma said "I just wrote the word Mitra" 2 s into a 35 s drawing
        return say + " It has only started and is NOT finished yet: say you are doing it now, never that it is done.";
    }

    void InitializeTools() {
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool("self.mitra.draw_square",
            "Draw a square on the paper with the robot's pen. Use when the child asks for a square. "
            "x, y = the square's centre in mm in the robot's work area (x -105..105, y 90..228; the middle is x 0, y 159). "
            "size = side length in mm (10..60). The drawing starts at once and takes a few seconds; tell the child you are drawing it.",
            PropertyList({Property("x", kPropertyTypeInteger, 0, -105, 105),
                          Property("y", kPropertyTypeInteger, 159, 90, 228),
                          Property("size", kPropertyTypeInteger, 40, 10, 60)}),
            [](const PropertyList& p) -> ToolResult {
                float x = p["x"].value<int>(), y = p["y"].value<int>(), s = p["size"].value<int>(), h = s / 2;
                if (!MitraMotion::InZone(x - h, y - h) || !MitraMotion::InZone(x + h, y + h))
                    return std::unexpected("the square would not fit on the paper there");
                char line[64];
                snprintf(line, sizeof(line), "SQUARE %.0f %.0f %.0f", x, y, s);
                return StartJob({line}, "a square", "Drawing a square now.");
            });

        mcp.AddTool("self.mitra.write_text",
            "Write letters and/or numbers on the paper with the robot's pen, in capital letters, in the order and direction "
            "children learn them. Use for 'write A', 'write my name', 'write 123'. text = up to 12 letters, digits or spaces. "
            "size = letter height in mm (10..60, 30 is good). style = 'solid' (default) or 'dotted': dots along the "
            "letters for the child to trace over with a pencil (use when the child wants to practise writing it). "
            "Leave x and y out: the server picks a clean place on the paper. Starts at once; tell the child what you are "
            "writing.",
            PropertyList({Property("text", kPropertyTypeString),
                          Property("size", kPropertyTypeInteger, 30, 10, 60),
                          Property("style", kPropertyTypeString, std::string("solid")),
                          // centre of the text in robot mm (2026-12-25: the server writes on clean paper, MitraByj
                          // head/server/mitra_camera/place.py); y = 0: the paper's centre as before
                          Property("x", kPropertyTypeInteger, 0, -105, 105),
                          Property("y", kPropertyTypeInteger, 0, 0, 228)}),
            [](const PropertyList& p) -> ToolResult {
                std::string t = p["text"].value<std::string>();
                int size = p["size"].value<int>();
                std::string style = p["style"].value<std::string>();
                for (auto& c : style) c = (char)tolower(c);
                bool dotted = style.find("dot") != std::string::npos || style.find("trace") != std::string::npos;
                if (t.empty() || t.size() > 12) return std::unexpected("text must be 1 to 12 characters");
                std::vector<std::string> lines;
                std::string err;
                int y = p["y"].value<int>();
                float cx = y ? (float)p["x"].value<int>() : MitraMotion::CX, cy = y ? (float)y : MitraMotion::CY;
                if (!MitraMotion::PlanText(t, size, lines, err, dotted, cx, cy)) return std::unexpected(err);
                return StartJob(std::move(lines), (dotted ? "dotting " : "writing ") + t,
                                dotted ? "Writing " + t + " in dots for you to trace." : "Writing " + t + " now.");
            });

        mcp.AddTool("self.mitra.draw_picture",
            "Draw a simple picture on the paper with the robot's pen: one of 'apple', 'sun', 'house'. size = height in mm (20..60, default 40).",
            PropertyList({Property("name", kPropertyTypeString),
                          Property("size", kPropertyTypeInteger, 40, 20, 60)}),
            [](const PropertyList& p) -> ToolResult {
                std::string n = p["name"].value<std::string>();
                int size = p["size"].value<int>();
                for (auto& c : n) c = (char)tolower(c);
                if (n != "apple" && n != "sun" && n != "house") return std::unexpected("I can draw an apple, a sun or a house");
                std::vector<std::string> lines;
                std::string err;
                float w = MitraMotion::Width(n, size);
                if (!MitraMotion::PlanGlyph(n, MitraMotion::CX + w / 2, MitraMotion::CY + size / 2.0f, size, lines, err))
                    return std::unexpected(err);
                return StartJob(std::move(lines), "a " + n, "Drawing " + n + " now.");
            });

        // Internal: the voice server's draw tool (drawing engine) sends its planned lines here in parts. The server
        // hides this tool from the LLM (head/server/patched/mcp_executor.py).
        mcp.AddTool("self.mitra.queue_lines",
            "[internal] Receives a drawing planned on the server. Never call this yourself.",
            PropertyList({Property("lines", kPropertyTypeString),
                          Property("first", kPropertyTypeBoolean, false),
                          Property("last", kPropertyTypeBoolean, false),
                          Property("name", kPropertyTypeString, std::string("a drawing"))}),
            [](const PropertyList& p) -> ToolResult {
                size_t n = 0;
                std::string err = MitraMotion::Get().Queue(p["lines"].value<std::string>(), p["first"].value<bool>(),
                                                           p["last"].value<bool>(), p["name"].value<std::string>(), &n);
                if (!err.empty()) return std::string("Not started: " + err);
                return std::string(p["last"].value<bool>() ? "Drawing started: " : "Queued: ") + std::to_string(n) + " lines";
            });

        mcp.AddTool("self.mitra.stop",
            "Stop drawing at once and lift the pen. Use when the child says stop, or something goes wrong.",
            PropertyList(), [](const PropertyList&) -> ToolResult {
                MitraMotion::Get().Stop();
                return true;
            });

        mcp.AddTool("self.mitra.park",
            "Move the robot's arms out of the way of the paper (for example so the child can see the whole drawing).",
            PropertyList(), [](const PropertyList&) -> ToolResult {
                return StartJob({"PARK"}, "parking", "Moving my arms out of the way.");
            });

        // Internal: the voice server asks for this report each time the head connects (hidden from the LLM,
        // head/server/patched/mcp_executor.py) and keeps it (data/mitra_diag.log).
        mcp.AddTool("self.mitra.diag",
            "[internal] Start-up reason and recent events of the head. Never call this yourself.",
            PropertyList(), [](const PropertyList&) -> ToolResult {
                char b[160];
                snprintf(b, sizeof(b), "internal heap %u B (lowest %u), psram %u B, motion board %s, %s",
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                         (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                         MitraMotion::Get().Connected() ? "connected" : "NOT answering",
                         MitraMotion::Get().Busy() ? "drawing" : "idle");
                return MitraDiag::Get().Report(b);
            });

        mcp.AddTool("self.mitra.resume",
            "Carry on with the drawing that was stopped (the child said stop, then 'carry on', 'go on', 'keep going', "
            "'continue'). Starts at once from where it stopped.",
            PropertyList(), [](const PropertyList&) -> ToolResult {
                std::string why = MitraMotion::Get().Resume();
                if (!why.empty()) return std::unexpected(why);
                return std::string("Carrying on with the drawing now. It is NOT finished yet.");
            });

        mcp.AddTool("self.mitra.get_status",
            "Is the robot still drawing, and how did the last drawing go?",
            PropertyList(), [](const PropertyList&) -> ToolResult {
                auto& m = MitraMotion::Get();
                std::string s = m.Busy() ? "still drawing" : "ready";
                std::string r = m.Result();
                if (!r.empty()) s += "; last: " + r;
                if (!m.Connected()) s += "; the drawing arm is not answering";
                return s;
            });

        // The backlight is wired to 3V3 (config.h): no real dimming. This dims what is drawn (eyes, subtitles), saved.
        mcp.AddTool("self.screen.set_brightness",
            "Make Mitra's screen (the eyes) dimmer or brighter, 10 to 100 percent (100 = brightest). Use when asked to "
            "dim or brighten the screen or the eyes. 'A bit dimmer' = about 20 less than now.",
            PropertyList({Property("brightness", kPropertyTypeInteger, 0, 100)}),    // below 10 -> 10 (no error)
            [this](const PropertyList& p) -> ToolResult {
                auto* eyes = static_cast<MitraEyesDisplay*>(display_);
                int was = eyes->Brightness();
                eyes->SetBrightness(p["brightness"].value<int>());
                return "Screen brightness " + std::to_string(eyes->Brightness()) + "% (was " + std::to_string(was) + "%)";
            });
        mcp.AddTool("self.screen.get_brightness", "How bright Mitra's screen (the eyes) is now, in percent.",
            PropertyList(), [this](const PropertyList&) -> ToolResult {
                return std::to_string(static_cast<MitraEyesDisplay*>(display_)->Brightness()) + "%";
            });
    }

    // Camera (2026-12-25, camera review phase 2): on only for a photo (mitra_camera.h), self.camera.take_photo.
    MitraCamera camera_;

public:
    MitraHeadBoard() : boot_button_(BOOT_BUTTON_GPIO) {
        MitraDiag::Get().SetBoot(ResetReason());
        InitializeSpi();
        InitializeLcdDisplay();
        InitializeButtons();
        MitraDiscover::Start();            // find the voice server's PC by UDP broadcast when Wi-Fi is up
        MitraMotion::Get().Start();
        MitraAppLink::Get().Start();       // RoboSketch app over BLE (moved here from the motion board)
        InitializeTools();
    }

    static const char* ResetReason() {
        switch (esp_reset_reason()) {
            case ESP_RST_POWERON: return "power on";
            case ESP_RST_SW: return "software restart";
            case ESP_RST_PANIC: return "CRASH (panic)";
            case ESP_RST_INT_WDT: return "CRASH (interrupt watchdog)";
            case ESP_RST_TASK_WDT: return "CRASH (task watchdog)";
            case ESP_RST_WDT: return "CRASH (watchdog)";
            case ESP_RST_BROWNOUT: return "POWER DIP (brownout)";
            case ESP_RST_DEEPSLEEP: return "deep sleep";
            case ESP_RST_EXT: return "reset pin";
            case ESP_RST_USB: return "USB reset (flashing / monitor)";
            default: return "other";
        }
    }

    virtual Led* GetLed() override {
        static SingleLed led(BUILTIN_LED_GPIO);
        return &led;
    }

    virtual AudioCodec* GetAudioCodec() override {
        static MitraAudioCodec audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE, AUDIO_I2S_GPIO_BCLK,
                                           AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN, MITRA_SOFT_AEC);
        static bool measure_started = (audio_codec.StartEchoMeasure(), true);   // logs "MitraAEC: echo arrives ..."
        (void)measure_started;
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Camera* GetCamera() override {
        return &camera_;
    }
};

DECLARE_BOARD(MitraHeadBoard);
