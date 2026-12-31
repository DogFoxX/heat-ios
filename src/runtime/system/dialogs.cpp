#include "dialog.h"

#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"

#include <cstring>
#include <mutex>

namespace console {
namespace {
std::mutex lock;
uint64_t questions = 0;
bool system_started = false;
} // namespace

int32_t Dialog::Initialize() {
    std::lock_guard hold(lock);
    if (status_ != dialog::kNone) return dialog::kReadyAlready;
    status_ = dialog::kReady;
    return 0;
}

int32_t Dialog::Terminate() {
    bool shown;
    {
        std::lock_guard hold(lock);
        if (status_ == dialog::kNone) return dialog::kNotReady;
        shown = status_ == dialog::kRunning;
        status_ = dialog::kNone;
        number_ = 0;
    }
    if (shown && dialogs.dismiss) dialogs.dismiss();
    return 0;
}

int32_t Dialog::Open(const Question &question) {
    uint64_t number;
    {
        std::lock_guard hold(lock);
        if (status_ == dialog::kNone) return dialog::kNotReady;
        if (status_ == dialog::kRunning) return dialog::kState;
        status_ = dialog::kRunning;
        number = number_ = ++questions;
    }
    HeatLog("dialog", "\"%s\" (%zu buttons)", question.text.c_str(), question.buttons.size());
    const auto answer = [this, number](int button) {
        std::lock_guard hold(lock);
        if (number_ != number || status_ != dialog::kRunning) return;
        button_ = button;
        status_ = dialog::kFinished;
    };
    if (dialogs.ask) dialogs.ask(question, answer);
    else if (!question.buttons.empty()) answer(0);
    return 0;
}

int32_t Dialog::Finish(int button) {
    std::lock_guard hold(lock);
    if (status_ == dialog::kNone) return dialog::kNotReady;
    if (status_ == dialog::kRunning) return dialog::kState;
    button_ = button;
    status_ = dialog::kFinished;
    return 0;
}

int32_t Dialog::Close() {
    {
        std::lock_guard hold(lock);
        if (status_ != dialog::kRunning) return dialog::kNotRunning;
        button_ = 0;
        status_ = dialog::kFinished;
    }
    if (dialogs.dismiss) dialogs.dismiss();
    return 0;
}

int32_t Dialog::Status() const {
    std::lock_guard hold(lock);
    return status_;
}

bool Dialog::Answer(int *button) const {
    std::lock_guard hold(lock);
    *button = button_;
    return status_ == dialog::kFinished;
}

} // namespace console

using namespace console;

PS4(int32_t, sceCommonDialogInitialize) {
    if (system_started) return int32_t(0x80B80002);
    system_started = true;
    return 0;
}
PS4(int32_t, sceCommonDialogIsUsed) { return 0; }

// --- Messages -----------------------------------------------------------------------------------

namespace {

Dialog message;

struct MessageParameters {
    uint8_t base[48];
    uint64_t bytes;
    uint32_t mode, padding;
    uint64_t user, progress, system;
    int32_t user_id;
};

std::string Text(uint64_t address) {
    const char *text = guest::At<char>(address);
    return text ? text : "";
}

} // namespace

PS4(int32_t, sceMsgDialogInitialize) { return message.Initialize(); }
PS4(int32_t, sceMsgDialogTerminate) { return message.Terminate(); }
PS4(int32_t, sceMsgDialogUpdateStatus) { return message.Status(); }
PS4(int32_t, sceMsgDialogOpen, const MessageParameters *p) {
    if (!p) return dialog::kNull;
    Question question;
    if (p->mode == 1 && p->user) { // the game's own words
        const uint32_t type = *guest::At<uint32_t>(p->user);
        question.text = Text(*guest::At<uint64_t>(p->user + 8));
        switch (type) {
        case 0: question.buttons = {"OK"}; break;
        case 1: case 7: question.buttons = {"Yes", "No"}; break;
        case 3: case 8: question.buttons = {"OK", "Cancel"}; break;
        case 6: question.can_cancel = true; break;
        case 9:
            if (const uint64_t names = *guest::At<uint64_t>(p->user + 16)) {
                question.buttons = {Text(*guest::At<uint64_t>(names)), Text(*guest::At<uint64_t>(names + 8))};
            }
            break;
        default: break; // 2 and 5: until the game closes it
        }
    } else if (p->mode == 2 && p->progress) {
        question.text = Text(*guest::At<uint64_t>(p->progress + 8));
        question.can_cancel = *guest::At<uint32_t>(p->progress) == 1;
        question.progress = 0;
    } else if (p->mode == 3 && p->system) {
        const uint32_t type = *guest::At<uint32_t>(p->system);
        question.text = type == 0   ? "No content is available."
                        : type == 1 ? "Chat is restricted for this account."
                        : type == 2 ? "User-generated content is restricted for this account."
                                    : "This is not available.";
        question.buttons = {"OK"};
    } else {
        return dialog::kParameter;
    }
    return message.Open(question);
}

// --- Text input ---------------------------------------------------------------------------------
// The game asks for text only online (names of crews, chat): it is told that the player cancelled.

namespace {
int32_t input = 0; // 0 none, 1 runs, 2 finished
}
PS4(int32_t, sceImeDialogInit) { return input ? int32_t(0x80BC0001) : (input = 2, 0); }
PS4(int32_t, sceImeDialogGetStatus) { return input; }
PS4(int32_t, sceImeDialogGetResult, uint32_t *result) {
    if (!input) return int32_t(0x80BC0107);
    if (!result) return int32_t(0x80BC0031);
    memset(result, 0, 16);
    result[0] = 1;
    return 0;
}
PS4(int32_t, sceImeDialogAbort) { return input ? 0 : int32_t(0x80BC0107); }
PS4(int32_t, sceImeDialogTerm) { return input ? (input = 0, 0) : int32_t(0x80BC0107); }

// --- Dialogs of the network ----------------------------------------------------------------------
// There is no PlayStation Network here: they close at once, cancelled.

#define CLOSED_DIALOG(name, open)                                                                                      \
    static Dialog name;                                                                                                \
    PS4(int32_t, sce##name##Initialize) { return name.Initialize(); }                                                  \
    PS4(int32_t, sce##name##Terminate) { return name.Terminate(); }                                                    \
    PS4(int32_t, sce##name##UpdateStatus) { return name.Status(); }                                                    \
    PS4(int32_t, open, const void *parameters) { return parameters ? name.Finish(-1) : dialog::kNull; }

CLOSED_DIALOG(InvitationDialog, sceInvitationDialogOpenA)
CLOSED_DIALOG(NpFriendListDialog, sceNpFriendListDialogOpenA)
CLOSED_DIALOG(NpProfileDialog, sceNpProfileDialogOpenA)
CLOSED_DIALOG(NpCommerceDialog, sceNpCommerceDialogOpen)

PS4(int32_t, sceInvitationDialogClose) { return InvitationDialog.Close(); }
// Cancelled is 1.
PS4(int32_t, sceInvitationDialogGetResultA, uint32_t *result) {
    int button;
    if (!result) return dialog::kNull;
    if (!InvitationDialog.Answer(&button)) return dialog::kNotFinished;
    result[3] = 1; // after the caller's value and an error number
    return 0;
}
PS4(int32_t, sceNpFriendListDialogGetResultA, uint32_t *result) {
    int button;
    if (!result) return dialog::kNull;
    if (!NpFriendListDialog.Answer(&button)) return dialog::kNotFinished;
    result[0] = 1;
    return 0;
}
PS4(int32_t, sceNpCommerceDialogGetResult, uint32_t *result) {
    int button;
    if (!result) return dialog::kNull;
    if (!NpCommerceDialog.Answer(&button)) return dialog::kNotFinished;
    result[0] = 1;
    *reinterpret_cast<bool *>(result + 1) = false;
    return 0;
}
PS4(int32_t, sceNpCommerceShowPsStoreIcon) { return 0; }
PS4(int32_t, sceNpCommerceHidePsStoreIcon) { return 0; }

static Dialog browser;
PS4(int32_t, sceWebBrowserDialogInitialize) { return browser.Initialize(); }
PS4(int32_t, sceWebBrowserDialogOpen, const void *parameters) { return parameters ? browser.Finish(-1) : dialog::kNull; }
PS4(int32_t, sceWebBrowserDialogUpdateStatus) { return browser.Status(); }
PS4(int32_t, sceWebBrowserDialogClose) { return browser.Close(); }

static const core::Reset reset([] {
    system_started = false, input = 0;
    for (Dialog *each : {&message, &InvitationDialog, &NpFriendListDialog, &NpProfileDialog, &NpCommerceDialog, &browser}) *each = {};
});
