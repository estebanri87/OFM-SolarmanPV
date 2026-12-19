#pragma once
#if defined(OPENKNX_WEBSERVER) && defined(ARDUINO_ARCH_ESP32)
#include "knxprod.h"
#include <cstdint>

class SolarmanPVModule;

namespace OpenKNX
{
    namespace Network
    {
        class WebRequest;
        class WebResponse;
    } // namespace Network
} // namespace OpenKNX

// Statusseite /spv im WebInterface von OFM-Network: Verbindung und Messwerte je Geraet und
// ein Testknopf "Jetzt abfragen". Live-Daten gehen ueber den gemeinsamen UI-Socket
// (Schluessel "spv").
class SolarmanPVWebPage
{
  public:
    explicit SolarmanPVWebPage(SolarmanPVModule& module)
        : _module(module) {}

    void setup();
    // Vom Modul-loop() aufgerufen: sendet die Zeilen geaenderter Geraete an offene Seiten.
    void loop();

  private:
    void handleStatus(OpenKNX::Network::WebRequest& req, OpenKNX::Network::WebResponse& res);
    void handlePoll(OpenKNX::Network::WebRequest& req, OpenKNX::Network::WebResponse& res);

    SolarmanPVModule& _module;
    // Zuletzt vollstaendig gesendeter Zaehlerstand je Geraet (SolarmanChannel::statusSeq)
    uint32_t _sentSeq[SPV_ChannelCount] = {};
    // Ein Geraet hat bis zu 68 Zeilen; passt nicht alles in den Sendepuffer, geht es im
    // naechsten Durchlauf bei _row weiter.
    uint8_t _device = 0xFF;
    uint8_t _row = 0;
    uint32_t _rowSeq = 0;
    uint32_t _lastSentMs = 0;
    volatile bool _sendAll = false;
};

#endif
