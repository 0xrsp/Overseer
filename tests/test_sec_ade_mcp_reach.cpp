// What an agent may read / drive through the ade chat tools (agent/delegate.h delegate_covers): another chat's
// folders must lie inside the caller's; a scratch folder counts only when flagged (the caller's own new chat).
#include "agent/delegate.h"
#include "agent/perm.h"
#include "test.h"

TEST(test_sec_ade_mcp_reach, "delegate: reading / driving other chats needs their folders inside the caller's") {
    const char* const proj[] = { "C:\\src\\app" };
    const char* const sub[] = { "C:\\src\\app\\web" };
    const char* const other[] = { "C:\\src\\other" };
    const char* const scratch_other[] = { "C:\\Users\\me\\AppData\\Roaming\\multi-acc-ade\\chats\\s123" };
    DelegateScope c = {};
    c.mode = PERM_ASK;
    c.roots = proj;
    c.root_count = 1;
    DelegateScope t = {};
    t.roots = sub;
    t.root_count = 1;
    CHECK(delegate_covers(&c, &t));
    t.roots = other;
    CHECK(!delegate_covers(&c, &t));
    // Another project-less chat: its scratch folder as a plain folder is not the caller's.
    t.roots = scratch_other;
    CHECK(!delegate_covers(&c, &t));
    t.mode = PERM_AUTO_EDIT;
    c.mode = PERM_AUTO_EDIT;
    char why[256];
    CHECK(!delegate_allowed(&c, &t, why, sizeof(why)));
    // Flagged as scratch (the caller's own new chat): reachable.
    t.roots = nullptr;
    t.root_count = 0;
    t.scratch = true;
    CHECK(delegate_covers(&c, &t) && delegate_allowed(&c, &t, why, sizeof(why)));
    // No folders at all: never.
    t.scratch = false;
    CHECK(!delegate_covers(&c, &t));
    // No caller folders (unknown caller): nothing.
    DelegateScope none = {};
    none.mode = PERM_ASK;
    t.roots = sub;
    t.root_count = 1;
    CHECK(!delegate_covers(&none, &t));
}
