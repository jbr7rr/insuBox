#ifndef IDS_COMMAND_CODEC_H
#define IDS_COMMAND_CODEC_H

#include "BasalProfileTransfer.h"
#include "IdsReadModel.h"
#include <array>
#include <control/IdsEnums.h>
#include <cstddef>
#include <cstdint>
#include <pump/PumpServiceMessages.h>

/**
 * @brief A command from the phone. Only the fields that belong to the op code are set.
 */
struct IdsCommand
{
    uint16_t opCode{0U};
    CommandResponse result{CommandResponse::SUCCESS}; ///< Anything else: refuse with this, the fields are not valid.
    TherapyControlState therapyState{TherapyControlState::UNDETERMINED};
    uint16_t bolusId{0U};
    uint16_t annunciationId{0U};
    float bolusUnits{0.0f};
    BolusActivationType activationType{BolusActivationType::UNDETERMINED};
    float tbrRateUph{0.0f};
    uint16_t tbrMinutes{0U};
    bool changesTbr{false};
    uint8_t templateNumber{0U}; ///< 1..BasalProfileTemplates::COUNT for single-template commands.
    uint8_t templateCount{0U};  ///< Count of valid entries in `templateNumbers`.
    std::array<uint8_t, BasalProfileTemplates::COUNT> templateNumbers{};
    bool hasUnknownTemplate{false}; ///< True when a template list contains an unknown template number.
    bool hasDuplicateTemplate{false};
    BasalProfileRecord profileRecord{};
};

/**
 * @brief Translation between the bytes of the IDD Command Control Point (IDS 4.6) and commands. Keeps no state.
 */
namespace ids_command_codec
{
    constexpr uint8_t BASAL_PROFILE_TEMPLATE_COUNT = BasalProfileTemplates::COUNT;
    constexpr size_t OP_CODE_LENGTH = sizeof(uint16_t);

    /**
     * @brief Read a command and check everything that does not depend on the state of the pump.
     *
     * @param data Bytes written by the phone.
     * @param length Number of bytes in @p data.
     * @return The command, or why it is refused.
     */
    IdsCommand parse(const uint8_t *data, size_t length);

    /**
     * @brief Encode a Response Code (IDS 4.6.2.1).
     *
     * @param requestOpCode Op code of the command that is answered.
     * @param response Result.
     * @return Response to indicate.
     */
    IdsPacket responseCode(uint16_t requestOpCode, CommandResponse response);

    /**
     * @brief Choose the response for a request that the pump refused.
     *
     * @param reason Reason from the pump.
     * @param isSecondBolus True for a bolus request while another bolus runs.
     * @return Response code value.
     */
    CommandResponse toResponse(SafetyRejectReason reason, bool isSecondBolus);

    /**
     * @brief Encode up to three time blocks of a basal profile (IDS 3.8.1.4).
     *
     * @param templateNumber 1-based template number.
     * @param profile Valid basal profile.
     * @param firstBlock Index of the first block, counting from 0.
     * @return Command Data to notify.
     */
    IdsPacket basalProfileRecord(uint8_t templateNumber, const BasalProfile &profile, uint8_t firstBlock);
} // namespace ids_command_codec

#endif // IDS_COMMAND_CODEC_H
