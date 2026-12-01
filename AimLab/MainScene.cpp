#include "pch.h"
#include "MainScene.h"
#include "NetworkClient.h"
#include "../Shared/PacketCodec.h"

namespace
{
    constexpr std::size_t RoomsPerPage = 6;
    constexpr float AutoRefreshIntervalSeconds = 1.0f;
    constexpr HudRect JoinButton{-0.82f, -0.78f, -0.30f, -0.59f};
    constexpr HudRect CreateButton{-0.26f, -0.78f, 0.26f, -0.59f};
    constexpr HudRect RefreshButton{0.30f, -0.78f, 0.82f, -0.59f};
    constexpr HudRect PrevButton{0.16f, 0.64f, 0.45f, 0.81f};
    constexpr HudRect NextButton{0.49f, 0.64f, 0.82f, 0.81f};

    HudRect RoomRow(std::size_t index)
    {
        float top = 0.54f - 0.158f * static_cast<float>(index % RoomsPerPage);
        return {-0.82f, top - 0.14f, 0.82f, top};
    }
}

MainScene::MainScene(NetworkClient& network) : network_(&network)
{
}

void MainScene::Initialize()
{
    SearchRoomList();
}

void MainScene::SearchRoomList()
{
    SearchRoomList(true);
}

void MainScene::SearchRoomList(bool manual)
{
    if (pendingListRequestId_ != 0)
    {
        if (manual && autoRefreshPending_)
        {
            autoRefreshPending_ = false;
            notice_.clear();
        }
        return;
    }

    Net::PacketData packet;
    std::uint32_t requestId = network_->NextRequestId();
    if (!Net::PacketCodec::EncodeTcp(Net::RoomListRequest{}, requestId, packet) || !network_->SendPacket(packet))
        throw std::runtime_error("방 목록을 요청하지 못했습니다.");
    pendingListRequestId_ = requestId;
    autoRefreshPending_ = !manual;
    autoRefreshElapsed_ = 0.0f;
    if (manual)
        notice_.clear();
}

void MainScene::UpdateRoomList(std::uint32_t requestId, const Net::RoomListResult& result)
{
    if (pendingListRequestId_ == 0 || requestId != pendingListRequestId_)
        return;

    // 새로고침으로 행 순서가 바뀌어도 선택했던 방 번호를 유지한다.
    Net::RoomId previousRoom = (!roomList_.empty() && selected_ < roomList_.size())
        ? roomList_[selected_].roomId : 0;
    pendingListRequestId_ = 0;
    autoRefreshPending_ = false;
    autoRefreshElapsed_ = 0.0f;
    roomList_ = result.rooms;
    std::sort(roomList_.begin(), roomList_.end(), [](const Net::RoomInfo& a, const Net::RoomInfo& b)
    {
        return a.roomId < b.roomId;
    });
    selected_ = 0;
    for (std::size_t i = 0; i < roomList_.size(); ++i)
    {
        if (roomList_[i].roomId == previousRoom)
        {
            selected_ = i;
            break;
        }
    }
}

void MainScene::RequestEntry(Net::RoomId roomId)
{
    std::string targetName = "Room";
    if (roomId == 0)
        targetName = roomNameInput_;
    else
    {
        for (const Net::RoomInfo& room : roomList_)
        {
            if (room.roomId == roomId)
            {
                targetName = room.roomName;
                break;
            }
        }
    }

    if (!network_->RequestGameRoom(roomId, roomNameInput_))
    {
        notice_ = "Could not send room request";
        return;
    }
    entering_ = true;
    enteringRoomName_ = std::move(targetName);
    autoRefreshElapsed_ = 0.0f;
}

void MainScene::BeginRoomNameEntry()
{
    editingRoomName_ = true;
    roomNameInput_.clear();
    notice_.clear();
}

bool MainScene::HandleRoomNameKey(unsigned char key)
{
    if (!editingRoomName_)
        return false;

    switch (key)
    {
    case 27:
        editingRoomName_ = false;
        notice_.clear();
        break;
    case '\b':
        if (!roomNameInput_.empty())
            roomNameInput_.pop_back();
        notice_.clear();
        break;
    case '\r':
        if (roomNameInput_.find_first_not_of(' ') == std::string::npos)
            notice_ = "Enter a room name";
        else
        {
            RequestEntry(0);
            editingRoomName_ = !entering_;
        }
        break;
    default:
        if (key >= ' ' && key <= '~' && roomNameInput_.size() < Net::MaxRoomNameBytes)
        {
            roomNameInput_.push_back(static_cast<char>(key));
            notice_.clear();
        }
        break;
    }
    return true;
}

bool MainScene::JoinRoom(const Net::RoomEnterResult& result)
{
    if (!entering_)
        return false;
    entering_ = false;
    std::string roomName = enteringRoomName_.empty() ? "Room" : std::move(enteringRoomName_);
    enteringRoomName_.clear();
    if (result.result == Net::ErrorCode::Ok)
    {
        roomId_ = result.room.version.context.roomId;
        leaveFailed_ = false;
        notice_.clear();
        return true;
    }

    SearchRoomList();
    switch (result.result)
    {
    case Net::ErrorCode::RoomNotFound: notice_ = roomName + " no longer exists"; break;
    case Net::ErrorCode::RoomFull:     notice_ = roomName + " is full"; break;
    case Net::ErrorCode::RoomPlaying:  notice_ = roomName + " already started"; break;
    default: notice_ = "Entry refused (" + std::to_string(static_cast<unsigned>(result.result)) + ")"; break;
    }
    return false;
}

void MainScene::ExitRoom()
{
    if (roomId_ == 0 || IsLeaving())
        return;

    pendingLeaveRequestId_ = network_->RequestLeaveRoom(roomId_);
    leaveFailed_ = !IsLeaving();
}

bool MainScene::OnRoomExited(std::uint32_t requestId, const Net::LeaveRoomResult& result)
{
    if (!IsLeaving() || requestId != pendingLeaveRequestId_ || result.roomId != roomId_)
        return false;

    if (result.result != Net::ErrorCode::Ok)
    {
        OnLeaveRejected(requestId);
        return false;
    }

    pendingLeaveRequestId_ = 0;
    roomId_ = 0;
    SearchRoomList();
    return true;
}

bool MainScene::OnLeaveRejected(std::uint32_t requestId)
{
    if (!IsLeaving() || requestId != pendingLeaveRequestId_)
        return false;

    pendingLeaveRequestId_ = 0;
    leaveFailed_ = true;
    return true;
}

bool MainScene::IsLeaving() const
{
    return pendingLeaveRequestId_ != 0;
}

const char* MainScene::LeaveButtonText() const
{
    if (IsLeaving())
        return "Leaving...";
    if (leaveFailed_)
        return "Retry leave [L]";
    return "Leave room [L]";
}

void MainScene::SelectRoom(std::size_t index)
{
    selected_ = index;
    notice_.clear();
}

bool MainScene::CanJoinSelectedRoom() const
{
    if (selected_ >= roomList_.size())
        return false;
    const Net::RoomInfo& room = roomList_[selected_];
    return room.state == Net::GameState::Preparing && room.playerCount < room.capacity;
}

void MainScene::Update(float deltaTime, const Input& input)
{
    if (editingRoomName_ || entering_ || IsLeaving())
    {
        autoRefreshElapsed_ = 0.0f;
        return;
    }
    if (pendingListRequestId_ != 0 && !autoRefreshPending_)
        return;

    autoRefreshElapsed_ += std::max(deltaTime, 0.0f);
    if (input.WasPressed('n') || input.WasPressed('N'))
        BeginRoomNameEntry();
    else if (input.WasPressed('r') || input.WasPressed('R'))
        SearchRoomList(true);
    else if (!roomList_.empty() && (input.WasPressed('w') || input.WasPressed('W')))
        SelectRoom((selected_ + roomList_.size() - 1) % roomList_.size());
    else if (!roomList_.empty() && (input.WasPressed('s') || input.WasPressed('S')))
        SelectRoom((selected_ + 1) % roomList_.size());
    else if (!roomList_.empty() && input.WasPressed('\r') && CanJoinSelectedRoom())
        RequestEntry(roomList_[selected_].roomId);
    else if (pendingListRequestId_ == 0 && autoRefreshElapsed_ >= AutoRefreshIntervalSeconds)
        SearchRoomList(false);
}

void MainScene::PickButton(float x, float y)
{
    if (editingRoomName_ || entering_ || IsLeaving() || (pendingListRequestId_ != 0 && !autoRefreshPending_))
        return;

    std::size_t first = selected_ / RoomsPerPage * RoomsPerPage;
    if (CreateButton.Contains(x, y))
        BeginRoomNameEntry();
    else if (RefreshButton.Contains(x, y))
        SearchRoomList(true);
    else if (JoinButton.Contains(x, y) && CanJoinSelectedRoom())
        RequestEntry(roomList_[selected_].roomId);
    else if (PrevButton.Contains(x, y) && first >= RoomsPerPage)
        SelectRoom(first - RoomsPerPage);
    else if (NextButton.Contains(x, y) && first + RoomsPerPage < roomList_.size())
        SelectRoom(first + RoomsPerPage);
    else
    {
        for (std::size_t i = first; i < std::min(first + RoomsPerPage, roomList_.size()); ++i)
        {
            if (RoomRow(i).Contains(x, y))
            {
                SelectRoom(i);
                break;
            }
        }
    }
}

Hud MainScene::GetHud() const
{
    Hud hud;
    hud.crosshair = false;
    hud.message = notice_;
    if (editingRoomName_)
    {
        hud.lines.push_back("New room");
        hud.message = notice_.empty() ? "Enter: Create   Esc: Cancel" : notice_;
        hud.lobbyButtons.push_back({RoomRow(0), "Name: " + roomNameInput_ + "_", true});
        return hud;
    }

    bool manualPending = pendingListRequestId_ != 0 && !autoRefreshPending_;
    bool available = !entering_ && !manualPending;
    if (entering_)
        hud.message = "Entering room...";
    else if (manualPending && notice_.empty())
        hud.message = "Loading room list...";
    else if (roomList_.empty() && notice_.empty())
        hud.message = "No rooms available";

    const std::size_t first = selected_ / RoomsPerPage * RoomsPerPage;
    std::string title = "Rooms (" + std::to_string(roomList_.size()) + ")";
    if (roomList_.size() > RoomsPerPage)
    {
        title += "    " + std::to_string(first / RoomsPerPage + 1) + "/"
            + std::to_string((roomList_.size() + RoomsPerPage - 1) / RoomsPerPage);
        hud.lobbyButtons.push_back({PrevButton, "Prev", available && first > 0});
        hud.lobbyButtons.push_back({NextButton, "Next", available && first + RoomsPerPage < roomList_.size()});
    }
    hud.lines.push_back(title);

    for (std::size_t i = first; i < std::min(first + RoomsPerPage, roomList_.size()); ++i)
    {
        const Net::RoomInfo& room = roomList_[i];
        std::string state = "Waiting";
        if (room.state == Net::GameState::Playing) state = "Playing";
        else if (room.state == Net::GameState::Results) state = "Results";
        std::string label = room.roomName + "      "
            + std::to_string(room.playerCount) + "/" + std::to_string(room.capacity) + "      " + state;
        hud.lobbyButtons.push_back({RoomRow(i), label, available, i == selected_});
    }
    hud.lobbyButtons.push_back({JoinButton, "Join [Enter]", available && CanJoinSelectedRoom()});
    hud.lobbyButtons.push_back({CreateButton, "New room [N]", available});
    hud.lobbyButtons.push_back({RefreshButton, "Refresh [R]", available});
    return hud;
}
