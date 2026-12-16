// AvatarMPTests: the one test executable of AvatarMP (docs/design/regression_testing.md "Unit tests").
// Each *_ut.h holds one MODULE of the Framework's unit harness; register it below.
// FW_TEST_FILTER=population,protocol runs only the modules whose name contains one of the substrings.
#include <unit.h>

#include "test_support.h"

#include "commands_ut.h"
#include "health_authority_ut.h"
#include "movement_ut.h"
#include "player_ut.h"
#include "protocol_ut.h"
#include "rules_ut.h"
#include "security_ut.h"
#include "snapshot_buffer_ut.h"
#include "streamed_assets_ut.h"
#include "version_ut.h"
#include "zones_ut.h"

int main() {
    UNIT_CREATE("AvatarMPTests");
    UNIT_MODULE(health_authority);
    UNIT_MODULE(security_rate_limits);
    UNIT_MODULE(movement_check);
    UNIT_MODULE(state_sanitize);
    UNIT_MODULE(population);
    UNIT_MODULE(game_rules_config);
    UNIT_MODULE(commands_parse);
    UNIT_MODULE(player_messages);
    UNIT_MODULE(protocol);
    UNIT_MODULE(snapshot_buffer_contract);
    UNIT_MODULE(streamed_assets_policy);
    UNIT_MODULE(zones_policy);
    UNIT_MODULE(version_gate);
    return UNIT_RUN();
}
