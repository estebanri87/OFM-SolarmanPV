#if defined(OPENKNX_WEBSERVER) && defined(ARDUINO_ARCH_ESP32)

#include "SolarmanPVWebPage.h"
#include "NetworkModule.h"
#include "OpenKNX/Charset.hpp"
#include "OpenKNX/Network/Webserver/WebRequest.h"
#include "OpenKNX/Network/Webserver/WebResponse.h"
#include "OpenKNX/Network/Webserver/Webserver.h"
#include "SlotCatalog.h"
#include "SolarmanChannel.h"
#include "SolarmanPVModule.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

using namespace OpenKNX::Network;

namespace
{
    std::string htmlEscape(const std::string& s)
    {
        std::string r;
        r.reserve(s.size());
        for (char c : s)
        {
            switch (c)
            {
                case '&': r += "&amp;"; break;
                case '<': r += "&lt;"; break;
                case '>': r += "&gt;"; break;
                case '"': r += "&quot;"; break;
                case '\'': r += "&#39;"; break;
                default: r += c; break;
            }
        }
        return r;
    }

    std::string jsonEscape(const std::string& s)
    {
        std::string r;
        r.reserve(s.size());
        for (char c : s)
        {
            if (c == '"' || c == '\\') r += '\\';
            if ((uint8_t)c < 0x20) continue; // Steuerzeichen haben in der Anzeige nichts verloren
            r += c;
        }
        return r;
    }

    // Beschreibung des Kanals aus der ETS (ISO-8859-15) -> UTF-8
    std::string channelName(uint8_t channelIndex)
    {
        const char* s = (const char* )knx.paramData(SPV_ParamBlockOffset + channelIndex * SPV_ParamBlockSize + SPV_DeviceName);
        std::string r;
        OpenKNX::Charset::encodeUtf8(r, s, strnlen(s, SPV_DeviceNameLength));
        return r;
    }

    void sendHtml(WebResponse& res, const std::string& html)
    {
        res.setContentType("text/html; charset=UTF-8");
        res.setLayout(true);
        res.setActiveMenu("/spv");
        res.send(html.c_str());
    }

    void sendBack(WebResponse& res, const char* message)
    {
        std::string html = "<div class='container'><meta http-equiv='refresh' content='1;url=/spv'>";
        html += "<h1>Solarman PV</h1><p>" + std::string(message) + "</p><p><a href='/spv'>Zurück</a></p></div>";
        sendHtml(res, html);
    }

    // Wie SolarmanV5Client::resultText(), aber fuer die Anzeige (mit Umlauten).
    const char* resultText(SolarmanV5Client::Result result)
    {
        switch (result)
        {
            case SolarmanV5Client::Ok: return "OK";
            case SolarmanV5Client::Pending: return "noch keine Abfrage";
            case SolarmanV5Client::ErrNotConfigured: return "nicht konfiguriert";
            case SolarmanV5Client::ErrBusy: return "bereits aktiv";
            case SolarmanV5Client::ErrSocket: return "Socket-Fehler";
            case SolarmanV5Client::ErrConnect: return "Verbindung abgelehnt";
            case SolarmanV5Client::ErrTimeout: return "Zeitüberschreitung";
            case SolarmanV5Client::ErrFrame: return "ungültiger V5-Rahmen";
            case SolarmanV5Client::ErrChecksum: return "V5-Prüfsumme falsch";
            case SolarmanV5Client::ErrRejected: return "abgewiesen (Logger-Seriennummer?)";
            case SolarmanV5Client::ErrCrc: return "Modbus-CRC falsch";
            case SolarmanV5Client::ErrModbus: return "Modbus-Exception";
            case SolarmanV5Client::ErrTooMany: return "ungültige Registeranzahl";
        }
        return "unbekannt";
    }

    // Eine Zelle, die sich im Betrieb aendert. Derselbe Text geht als HTML in die Seite und
    // als JSON ueber den UI-Socket. cls bleibt leer, wenn die Zelle keine Farbe hat.
    struct Cell
    {
        std::string text;
        const char* cls = "";
    };

    // Zeilen der Verbindungstabelle, die sich im Betrieb aendern. Jedes Geraet hat diese
    // Zeilen 0..FACT_COUNT-1, danach folgen seine aktiven Messwerte.
    const uint8_t FACT_COUNT = 4;
    const char* const FACT_KEYS[FACT_COUNT] = {"on", "sn", "last", "res"};

    Cell factCell(const SolarmanChannel& channel, uint8_t fact)
    {
        Cell c;
        switch (fact)
        {
            case 0:
                c.text = channel.reachable() ? "ja" : "nein";
                c.cls = channel.reachable() ? "green" : "red";
                break;
            case 1:
                if (!channel.serialKnown())
                    c.text = "wird ermittelt";
                else if (channel.loggerSerial() == 0)
                    c.text = "-"; // Modbus TCP kennt keine Seriennummer
                else
                    c.text = std::to_string(channel.loggerSerial());
                break;
            case 2:
                if (channel.lastPollMs() == 0)
                    c.text = "noch keine";
                else
                    c.text = "vor " + std::to_string((millis() - channel.lastPollMs()) / 1000) + " s";
                break;
            default:
            {
                const SolarmanV5Client::Result result = channel.lastResult();
                c.text = resultText(result);
                c.cls = (result == SolarmanV5Client::Ok) ? "green" : (result == SolarmanV5Client::Pending) ? "gray" : "red";
                break;
            }
        }
        return c;
    }

    // Messwert der aktiven Zeile mit Einheit. Die Einheit folgt dem DPT des Slots, also dem,
    // was auch auf den Bus geht; Energie rechnet die Tabelle in kWh.
    Cell valueCell(const SolarmanChannel& channel, uint8_t row)
    {
        Cell c;
        float value = 0.0f;
        if (!channel.rowValue(row, value))
        {
            c.text = "-";
            return c;
        }

        const Spv::Slot& def = Spv::SLOTS[channel.slotOfRow(row)];
        int decimals = 2;
        const char* unit = "";
        switch (def.encoding)
        {
            case Spv::EncEnergyWh:
                decimals = 3;
                unit = " kWh";
                break;
            case Spv::EncPercent:
                decimals = 1;
                unit = " %";
                break;
            case Spv::EncTemp:
                decimals = 1;
                unit = " °C";
                break;
            case Spv::EncU16:
                decimals = 0;
                if (def.dptSub == 7) unit = " h";
                break;
            case Spv::EncU8:
                decimals = 0;
                break;
            default: // EncFloat, DPT 14.x
                if (def.dptSub == 56) unit = " W";
                else if (def.dptSub == 27) unit = " V";
                else if (def.dptSub == 19) unit = " A";
                else if (def.dptSub == 33) unit = " Hz";
                break;
        }

        char text[32];
        snprintf(text, sizeof(text), "%.*f", decimals, (double)value);
        if (decimals > 0)
        {
            // Nullen am Ende weglassen: "230.50" -> "230.5", "12.000" -> "12"
            size_t len = strlen(text);
            while (len > 0 && text[len - 1] == '0')
                text[--len] = 0;
            if (len > 0 && text[len - 1] == '.')
                text[--len] = 0;
        }
        if (strcmp(text, "-0") == 0)
            strcpy(text, "0");
        char* point = strchr(text, '.');
        if (point != nullptr)
            *point = ','; // deutsches Dezimalkomma
        c.text = std::string(text) + unit;
        return c;
    }

    // id der Tabellenzeile: "d<Geraet>-<Schluessel>" fuer die Verbindung, "d<Geraet>s<Slot>"
    // fuer einen Messwert (Slot 1-basiert wie in SlotCatalog.h).
    std::string rowId(const SolarmanChannel& channel, uint8_t deviceIndex, uint8_t row)
    {
        std::string id = "d" + std::to_string(deviceIndex + 1);
        if (row < FACT_COUNT)
            return id + "-" + FACT_KEYS[row];
        return id + "s" + std::to_string(channel.slotOfRow((uint8_t)(row - FACT_COUNT)) + 1);
    }

    Cell rowCell(const SolarmanChannel& channel, uint8_t row)
    {
        return (row < FACT_COUNT) ? factCell(channel, row) : valueCell(channel, (uint8_t)(row - FACT_COUNT));
    }

    std::string rowJson(const SolarmanChannel& channel, uint8_t deviceIndex, uint8_t row)
    {
        const Cell c = rowCell(channel, row);
        std::string json = "{\"id\":\"" + rowId(channel, deviceIndex, row) + "\",\"f\":{\"v\":\"" + jsonEscape(c.text) + "\"}";
        if (c.cls[0])
            json += ",\"c\":{\"v\":\"" + std::string(c.cls) + "\"}";
        json += "}";
        return json;
    }

    // <tr id=...><td>Bezeichnung</td><td data-f='v'>Wert</td></tr>
    std::string rowHtml(const SolarmanChannel& channel, uint8_t deviceIndex, uint8_t row, const char* label)
    {
        const Cell c = rowCell(channel, row);
        std::string html = "<tr id='" + rowId(channel, deviceIndex, row) + "'><td>" + htmlEscape(label) + "</td><td data-f='v'";
        if (c.cls[0])
            html += " class='" + std::string(c.cls) + "'";
        html += ">" + htmlEscape(c.text) + "</td></tr>";
        return html;
    }
} // namespace

void SolarmanPVWebPage::setup()
{
    openknxNetwork.webserver.addMenuItem("Solarman PV", "/spv", 63);
    openknxNetwork.webserver.addRoute(WEB_GET, "/spv", [this](WebRequest& req, WebResponse& res) { handleStatus(req, res); });
    openknxNetwork.webserver.addRoute(WEB_GET, "/spv/poll", [this](WebRequest& req, WebResponse& res) { handlePoll(req, res); });
    // Neu verbundene Seite: alle Zeilen einmal senden. Hier nur merken, gesendet wird im loop().
    openknxNetwork.webserver.ui.receiveMessage([this](const char* key, const char* data, size_t len) {
        (void)data;
        (void)len;
        if (strcmp(key, "connect") == 0) _sendAll = true;
    });
}

void SolarmanPVWebPage::loop()
{
    auto& webserver = openknxNetwork.webserver;
    if (!webserver.ui.hasClients()) return;
    if (millis() - _lastSentMs < 500) return;
    _lastSentMs = millis();

    if (_sendAll)
    {
        _sendAll = false;
        // 0 kommt als Zaehlerstand nicht vor: damit gilt jedes Geraet als geaendert
        memset(_sentSeq, 0, sizeof(_sentSeq));
        _row = 0;
    }

    for (uint8_t i = 0; i < SPV_ChannelCount; i++)
    {
        SolarmanChannel* channel = _module.channelAt(i);
        if (channel == nullptr) continue;
        if (channel->statusSeq() == _sentSeq[i]) continue;

        if (_device != i)
        {
            _device = i;
            _row = 0;
        }
        // Stand beim Start merken: aendert sich das Geraet waehrend des Sendens noch einmal,
        // geht es danach erneut komplett raus.
        if (_row == 0) _rowSeq = channel->statusSeq();

        const uint8_t total = (uint8_t)(FACT_COUNT + channel->activeSlots());
        for (; _row < total; _row++)
        {
            const std::string json = rowJson(*channel, i, _row);
            // Sendepuffer voll: beim naechsten Durchlauf bei dieser Zeile weitermachen
            if (!webserver.txFits("spv", json.size())) return;
            webserver.ui.sendMessage("spv", json.c_str(), json.size());
        }
        _sentSeq[i] = _rowSeq;
        _row = 0;
    }
}

void SolarmanPVWebPage::handleStatus(WebRequest& req, WebResponse& res)
{
    (void)req;
    std::string html = "<div class='container'><h1>Solarman PV</h1>";
    if (_module._assistant.running())
        html += "<p class='yellow'>Der ETS-Assistent misst gerade. Solange ruht die Abfrage der Geräte.</p>";

    uint8_t shown = 0;
    for (uint8_t i = 0; i < SPV_ChannelCount; i++)
    {
        SolarmanChannel* channel = _module.channelAt(i);
        if (channel == nullptr) continue;
        shown++;
        const std::string n = std::to_string(i + 1);

        const std::string name = channelName(i);
        html += "<h2>Gerät " + n + (name.empty() ? "" : ": " + htmlEscape(name)) + "</h2>";
        html += "<table class='attribute-table'><tbody>";
        html += "<tr id='d" + n + "-ip'><td>Logger</td>";
        if (channel->configured())
            html += "<td data-f='v'>" + htmlEscape(channel->loggerHost()) + ":" + std::to_string(channel->loggerPort()) + "</td></tr>";
        else
            html += "<td data-f='v' class='red'>keine IP-Adresse eingestellt</td></tr>";
        html += rowHtml(*channel, i, 0, "Erreichbar");
        html += rowHtml(*channel, i, 1, "Seriennummer");
        html += "<tr id='d" + n + "-cnt'><td>Aktive Werte</td><td data-f='v'>" + std::to_string(channel->activeSlots()) + "</td></tr>";
        html += "<tr id='d" + n + "-blk'><td>Blöcke</td><td data-f='v'>" + std::to_string(channel->blockCount()) + "</td></tr>";
        html += "<tr id='d" + n + "-int'><td>Abfrageintervall</td><td data-f='v'>";
        html += (channel->pollIntervalS() == 0) ? std::string("keine zyklische Abfrage") : std::to_string(channel->pollIntervalS()) + " s";
        html += "</td></tr>";
        html += rowHtml(*channel, i, 2, "Letzte Abfrage");
        html += rowHtml(*channel, i, 3, "Letztes Ergebnis");
        html += "</tbody></table>";
        html += "<p><a href='/spv/poll?ch=" + n + "'>Jetzt abfragen</a></p>";

        html += "<table><thead><tr><th>Bezeichnung</th><th>Wert</th></tr></thead><tbody>";
        const uint8_t active = channel->activeSlots();
        for (uint8_t row = 0; row < active; row++)
            html += rowHtml(*channel, i, (uint8_t)(FACT_COUNT + row), Spv::SLOTS[channel->slotOfRow(row)].label);
        if (active == 0)
            html += "<tr><td colspan='2'>Kein Messwert aktiv.</td></tr>";
        html += "</tbody></table>";
    }
    if (shown == 0)
        html += "<p>Kein Gerät aktiviert. Geräte werden in der ETS aktiviert.</p>";
    else
        html += "<p class='gray'>Die Werte erscheinen nach der ersten erfolgreichen Abfrage. „-“ heißt: Der Registerblock dieses Werts wurde nicht gelesen.</p>";

    // base.js wird mit defer geladen: OpenKNX gibt es erst ab DOMContentLoaded.
    html += "<script>document.addEventListener('DOMContentLoaded',function(){OpenKNX.on('spv',function(d){"
            "var j=JSON.parse(d);"
            "var r=document.getElementById(j.id);if(!r)return;"
            "for(var k in j.f){var c=r.querySelector('[data-f=\"'+k+'\"]');if(c){c.textContent=j.f[k];if(j.c&&j.c[k])c.className=j.c[k];}}"
            "});});</script>";
    html += "</div>";
    sendHtml(res, html);
}

void SolarmanPVWebPage::handlePoll(WebRequest& req, WebResponse& res)
{
    const int deviceNumber = atoi(req.getQueryParam("ch").c_str());
    SolarmanChannel* channel = nullptr;
    if (deviceNumber >= 1 && deviceNumber <= SPV_ChannelCount)
        channel = _module.channelAt((uint8_t)(deviceNumber - 1));
    if (channel == nullptr || !channel->configured())
    {
        sendBack(res, "Unbekanntes oder nicht konfiguriertes Gerät.");
        return;
    }
    if (_module._assistant.running())
    {
        sendBack(res, "Der ETS-Assistent misst gerade, die Abfrage ruht solange.");
        return;
    }
    // Nur anfordern: die Abfrage selbst startet der Kanal in seinem naechsten loop().
    if (!channel->requestPoll())
    {
        sendBack(res, "Das Gerät wird gerade abgefragt, oder es ist keine zyklische Abfrage eingestellt.");
        return;
    }
    sendBack(res, "Die Abfrage wurde angefordert.");
}

#endif
