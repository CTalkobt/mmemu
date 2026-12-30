#include "drive_status_pane.h"
#include <wx/filedlg.h>
#include <wx/statline.h>
#include "libdevices/main/io_registry.h"
#include "libcore/main/machine_desc.h"
#include <filesystem>

namespace fs = std::filesystem;

DriveStatusPane::DriveStatusPane(wxWindow* parent)
    : wxPanel(parent, wxID_ANY)
{
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    m_scroll = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL);
    m_scroll->SetScrollRate(0, 10);
    m_mainSizer = new wxBoxSizer(wxVERTICAL);
    m_scroll->SetSizer(m_mainSizer);
    sizer->Add(m_scroll, 1, wxEXPAND | wxALL, 5);
    SetSizer(sizer);
}

namespace {
bool s_apple2 = false;     // the Apple II's Disk II drives (units 1, 2)
bool s_bbc = false;        // the BBC Micro's 8271 drives (units 0, 1)
bool s_trs80 = false;      // the TRS-80 Model I/III/4's floppies (units 1-4 = drives :0-:3)

// A Commodore drive with a true drive behind it (#552): IecDrive answers
// "drives" with "Drive8: on, unit 8, 1541, true drive, ..."
const char* const TYPES[] = {"1541", "1541-II", "1571", "1581"};
bool driveStatus(IOHandler* h, std::string& line) {
    line.clear();
    return h->deviceCommand("drives", {}, line) && !line.empty();
}
int typeIndex(const std::string& line) {
    for (int i = 3; i >= 0; --i)
        if (line.find(std::string(", ") + TYPES[i] + ",") != std::string::npos) return i;
    return 0;
}
bool trueMode(const std::string& line) { return line.find("true drive") != std::string::npos; }

/** "Unit 8: IDLE T:18 S:00"; Atari drives (units 1-4) as "D1: IDLE S:0001";
 *  the Apple II's as "S6,D1: IDLE T:17"; the BBC's as "Drv 0: IDLE T:00". */
wxString unitLabel(int unit, const char* state, int t, int s) {
    if (s_apple2) return wxString::Format("S6,D%d: %s T:%02d", unit, state, t);
    if (s_bbc) return wxString::Format("Drv %d: %s T:%02d", unit, state, t);
    if (s_trs80) return wxString::Format(":%d: %s T:%02d S:%02d", unit - 1, state, t, s);
    if (unit < 8) return wxString::Format("D%d: %s S:%04d", unit, state, s);
    return wxString::Format("Unit %d: %s T:%02d S:%02d", unit, state, t, s);
}
}  // namespace

void DriveStatusPane::SetMachine(MachineDescriptor* md) {
    m_md = md;
    s_apple2 = md && md->machineId.rfind("apple2", 0) == 0;
    s_bbc = md && md->machineId.rfind("bbc", 0) == 0;
    s_trs80 = md && md->machineId.rfind("trs80", 0) == 0;
    m_drives.clear();
    m_mainSizer->Clear(true);

    if (m_md && m_md->ioRegistry) {
        std::vector<IOHandler*> handlers;
        m_md->ioRegistry->enumerate(handlers);
        // BBC drive 0, Atari D1:-D4: (units 1-4) and the common Commodore drive units
        std::vector<int> units = {0, 1, 2, 3, 4, 8, 9, 10, 11};
        for (int unit : units) {
            for (auto* h : handlers) {
                int t, s;
                bool led;
                if (h->getDiskStatus(unit, t, s, led)) {
                    // This handler supports this unit
                    auto* driveSizer = new wxBoxSizer(wxHORIZONTAL);
                    auto* infoSizer = new wxBoxSizer(wxVERTICAL);
                    
                    auto* label = new wxStaticText(m_scroll, wxID_ANY, unitLabel(unit, "IDLE", t, s));
                    label->SetFont(wxFont(10, wxFONTFAMILY_TELETYPE, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_NORMAL));
                    
                    auto* fileLabel = new wxStaticText(m_scroll, wxID_ANY, "Empty");
                    fileLabel->SetFont(wxFont(9, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_ITALIC, wxFONTWEIGHT_NORMAL));
                    fileLabel->SetForegroundColour(*wxBLACK);

                    infoSizer->Add(label, 0, wxEXPAND);
                    infoSizer->Add(fileLabel, 0, wxEXPAND);

                    auto* ledPanel = new wxPanel(m_scroll, wxID_ANY, wxDefaultPosition, wxSize(16, 16));
                    ledPanel->SetBackgroundColour(*wxLIGHT_GREY);
                    
                    auto* mountBtn = new wxButton(m_scroll, unit, "Mount...");
                    auto* ejectBtn = new wxButton(m_scroll, unit, "Eject");

                    driveSizer->Add(ledPanel, 0, wxALIGN_CENTER | wxALL, 5);
                    driveSizer->Add(infoSizer, 1, wxALIGN_CENTER | wxALL, 5);
                    driveSizer->Add(mountBtn, 0, wxALIGN_CENTER | wxALL, 5);
                    driveSizer->Add(ejectBtn, 0, wxALIGN_CENTER | wxALL, 5);

                    // The drive's type, and mmsim's DOS or a true drive
                    wxChoice* typeChoice = nullptr;
                    wxChoice* modeChoice = nullptr;
                    std::string status;
                    if (unit >= 8 && driveStatus(h, status)) {
                        auto* optSizer = new wxBoxSizer(wxHORIZONTAL);
                        wxArrayString types, modes;
                        for (const char* t : TYPES) types.Add(t);
                        modes.Add("mmsim DOS");
                        modes.Add("True drive");
                        typeChoice = new wxChoice(m_scroll, unit, wxDefaultPosition, wxDefaultSize, types);
                        modeChoice = new wxChoice(m_scroll, unit, wxDefaultPosition, wxDefaultSize, modes);
                        typeChoice->SetToolTip("The drive's model (in true-drive mode, its ROM and hardware)");
                        modeChoice->SetToolTip("mmsim's own DOS answers the serial bus (fast), or a true drive "
                                               "runs its DOS ROM on its own 6502 (fast loaders, copy protection)");
                        typeChoice->SetSelection(typeIndex(status));
                        modeChoice->SetSelection(trueMode(status) ? 1 : 0);
                        typeChoice->Bind(wxEVT_CHOICE, &DriveStatusPane::OnDriveOption, this);
                        modeChoice->Bind(wxEVT_CHOICE, &DriveStatusPane::OnDriveOption, this);
                        optSizer->AddSpacer(26);
                        optSizer->Add(typeChoice, 0, wxALIGN_CENTER | wxRIGHT, 5);
                        optSizer->Add(modeChoice, 0, wxALIGN_CENTER);
                        auto* col = new wxBoxSizer(wxVERTICAL);
                        col->Add(driveSizer, 0, wxEXPAND);
                        col->Add(optSizer, 0, wxEXPAND | wxBOTTOM, 3);
                        m_mainSizer->Add(col, 0, wxEXPAND | wxALL, 5);
                    } else {
                        m_mainSizer->Add(driveSizer, 0, wxEXPAND | wxALL, 5);
                    }
                    m_mainSizer->Add(new wxStaticLine(m_scroll, wxID_ANY), 0, wxEXPAND | wxLEFT | wxRIGHT, 10);

                    m_drives.push_back({unit, h, label, fileLabel, ledPanel, typeChoice, modeChoice});

                    mountBtn->Bind(wxEVT_BUTTON, &DriveStatusPane::OnMount, this);
                    ejectBtn->Bind(wxEVT_BUTTON, &DriveStatusPane::OnEject, this);
                    break; 
                }
            }
        }
    }
    
    if (m_drives.empty()) {
        m_mainSizer->Add(new wxStaticText(m_scroll, wxID_ANY, "No drives found"), 0, wxALL, 10);
    }

    m_mainSizer->Layout();
    m_scroll->FitInside();
    RefreshStatus();
}

void DriveStatusPane::RefreshStatus() {
    for (auto& drive : m_drives) {
        int t, s;
        bool led;
        if (drive.handler->getDiskStatus(drive.unit, t, s, led)) {
            std::string path = drive.handler->getMountedDiskPath(drive.unit);
            bool isMounted = !path.empty();
            
            drive.label->SetLabel(unitLabel(drive.unit, led ? "BUSY" : (isMounted ? "IDLE" : "OFF "), t, s));
            
            if (isMounted) {
                drive.fileLabel->SetLabel(fs::path(path).filename().string());
                drive.fileLabel->SetForegroundColour(*wxBLUE);
            } else {
                drive.fileLabel->SetLabel("Empty");
                drive.fileLabel->SetForegroundColour(*wxLIGHT_GREY);
            }

            // LED: Red if busy, Green if mounted, Grey if empty
            if (led) {
                drive.led->SetBackgroundColour(*wxRED);
            } else if (isMounted) {
                drive.led->SetBackgroundColour(wxColour(0, 180, 0)); // Green
            } else {
                drive.led->SetBackgroundColour(*wxLIGHT_GREY);
            }
            drive.led->Refresh();
            // The CLI may have changed the type or mode
            std::string status;
            if (drive.type && driveStatus(drive.handler, status)) {
                const int ti = typeIndex(status), mi = trueMode(status) ? 1 : 0;
                if (drive.type->GetSelection() != ti) drive.type->SetSelection(ti);
                if (drive.mode->GetSelection() != mi) drive.mode->SetSelection(mi);
            }
        }
    }
}

void DriveStatusPane::OnDriveOption(wxCommandEvent& event) {
    const int unit = event.GetId();
    for (auto& drive : m_drives) {
        if (drive.unit != unit || !drive.type) continue;
        const bool isType = event.GetEventObject() == drive.type;
        std::string out;
        const std::string value = isType ? TYPES[drive.type->GetSelection()]
                                         : drive.mode->GetSelection() ? "true" : "dos";
        drive.handler->deviceCommand("drives", {drive.handler->name(), isType ? "type" : "mode", value}, out);
        if (out.rfind("Error: ", 0) == 0) wxMessageBox(wxString(out.substr(7)).Trim(), "Drive", wxICON_ERROR);
        RefreshStatus();
        break;
    }
}

void DriveStatusPane::OnMount(wxCommandEvent& event) {
    int unit = event.GetId();
    // Each format, also gzipped (x.d64.gz) or in a zip (#233), either case
    auto filter = [](const wxString& desc, std::initializer_list<const char*> exts) {
        wxString shown, pat;
        for (const char* e : exts) {
            const wxString x(e);
            shown += (shown.empty() ? "*." : ";*.") + x;
            for (const wxString& v : {x, x.Upper()}) pat += "*." + v + ";*." + v + ".gz;*." + v + ".GZ;";
        }
        pat += "*.zip;*.ZIP";
        return desc + " (" + shown + ";*.gz;*.zip)|" + pat;
    };
    wxFileDialog openFileDialog(this, "Mount Disk", "", "",
                       s_apple2 ? filter("Apple II disk images", {"dsk", "do", "po", "nib", "woz"})
                       : s_bbc ? filter("BBC DFS disc images", {"ssd", "dsd"})
                       : s_trs80 ? filter("TRS-80 disk images", {"dmk", "dsk", "jv1", "jv3"})
                       : unit < 8 ? filter("Atari disk images", {"atr"})
                                : filter("Disk images", {"d64", "d71", "d80", "d81", "d82", "g64", "g71", "p64", "imd", "img", "prg"}),
                       wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (openFileDialog.ShowModal() == wxID_OK) {
        std::string path = openFileDialog.GetPath().ToStdString();
        for (auto& drive : m_drives) {
            if (drive.unit == unit) {
                if (drive.handler->mountDisk(unit, path)) {
                    RefreshStatus();
                } else {
                    wxMessageBox("Failed to mount disk image.", "Error", wxICON_ERROR);
                }
                break;
            }
        }
    }
}

void DriveStatusPane::OnEject(wxCommandEvent& event) {
    int unit = event.GetId();
    for (auto& drive : m_drives) {
        if (drive.unit == unit) {
            drive.handler->ejectDisk(unit);
            RefreshStatus();
            break;
        }
    }
}
