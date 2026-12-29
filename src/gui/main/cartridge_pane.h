#pragma once
#include <wx/wx.h>
#include "libmem/main/ibus.h"

class ICartridgeHandler;

/**
 * Before a cartridge with unsaved flash, EEPROM or store goes (eject,
 * another attached): ask whether to save it. False if the user cancels or
 * the save fails.
 */
bool keepCartridgeChanges(wxWindow* parent, ICartridgeHandler* cart);

class CartridgePane : public wxPanel {
public:
    CartridgePane(wxWindow* parent);
    
    void SetBus(IBus* bus);
    void RefreshMetadata();

private:
    void OnEject(wxCommandEvent& event);
    
    IBus* m_bus = nullptr;
    wxStaticText* m_infoText;
    wxButton* m_ejectBtn;
};
