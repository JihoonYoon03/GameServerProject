#include "pch.h"
#include "Room.h"
#include "../Shared/PacketCodec.h"
#include "../Shared/ShootingRange.h"

#include <algorithm>
#include <cmath>
#include <GL/glm/gtc/matrix_transform.hpp>
#include <utility>
#include <variant>

namespace
{
	// 배정 구역 스폰 위치에서 중앙 사격 구역(0, 0, 0)을 바라보는 초기 yaw(도)를 계산한다.
	Net::PlayerPose SpawnPoseForArea(const Net::AreaData& area)
	{
		glm::vec3 position = glm::vec3(area.spawnTransform[3]);
		float yaw = glm::degrees(std::atan2(position.x, position.z));
		return {position, yaw, 0.0f};
	}
}

Room::Room()
{
	InitializeCriticalSection(&commandCS_);
}

Room::Room(Net::RoomId roomId, PacketSender sender, const std::string& roomName)
	: Room()
{
	m_state.version.context.roomId = roomId;
	m_state.roomName = roomName;
	m_SendPacket = std::move(sender);
}

Room::Room(Net::MatchContext context, Target& targets,
	std::vector<TargetRecipient> recipients, PacketSender sender)
	: Room()
{
	m_state.version.context = context;
	targets_ = &targets;
	targetRecipients_ = std::move(recipients);
	m_SendPacket = std::move(sender);
}

Room::~Room()
{
	StopRoom();
	DeleteCriticalSection(&commandCS_);
}

void Room::AssignPlayerAreas()
{
	if (m_state.vAreas.empty())
	{
		//1인 방은 원래대로 남쪽 구역을 사용하고, 다인 방은 정원만큼 구역을 준비한다.
		std::size_t areaCount = (std::min)(static_cast<std::size_t>(m_state.capacity),
			ShootingRange::AreaCenters.size());
		for (std::size_t index = 0; index < areaCount; ++index)
		{
			std::size_t centerIndex = (ShootingRange::SouthArea + index) % ShootingRange::AreaCenters.size();
			glm::vec3 center = ShootingRange::AreaCenters[centerIndex];
			glm::vec3 spawnPosition = center + glm::vec3(0, 1, 0);
			float spawnYaw = glm::degrees(std::atan2(spawnPosition.x, spawnPosition.z));
			Net::AreaData area;
			area.areaId = static_cast<std::uint8_t>(index);
			area.movementBounds.min = center - glm::vec3(ShootingRange::AreaInnerHalfSize);
			area.movementBounds.max = center + glm::vec3(ShootingRange::AreaInnerHalfSize);
			area.spawnTransform = glm::rotate(
				glm::translate(glm::mat4(1.0f), spawnPosition),
				glm::radians(spawnYaw), glm::vec3(0, 1, 0));
			m_state.vAreas.push_back(area);
		}
		m_vWorldBoxes.clear();

		//스테이지 지형 정보 저장
		for (const glm::vec3& areaCenter : ShootingRange::AreaCenters)
			for (const ShootingRange::AreaPart& part : ShootingRange::AreaParts)
				if (part.solid)
				{
					glm::vec3 wallCenter = areaCenter + part.offset;
					m_vWorldBoxes.push_back({wallCenter - part.halfSize, wallCenter + part.halfSize});
				}
	}

	for (ClientPlayer& player : m_vPlayers)
	{
		if (player.m_PlayerData.areaId != Net::UnassignedArea)
			continue;

		// 새 참가자만 빈 구역에 배정한다. 기존 참가자의 구역과 위치는 유지한다.
		const auto area = std::find_if(m_state.vAreas.begin(), m_state.vAreas.end(), [&](const Net::AreaData& candidate)
		{
			return std::none_of(m_vPlayers.begin(), m_vPlayers.end(), [&](const ClientPlayer& occupant)
			{
				return occupant.m_PlayerData.areaId == candidate.areaId;
			});
		});
		if (area != m_state.vAreas.end())
		{
			player.m_PlayerData.areaId = area->areaId;
			player.m_PlayerData.pose = SpawnPoseForArea(*area);
		}
	}
}

void Room::EnterPlayer(const Net::RoomCommand& command, const Net::RoomEnterCommand& enter)
{
	Net::RoomEnterResult result;
	if (!enter.UDPRegistered)
		result.result = Net::ErrorCode::UdpNotRegistered;
	else if (!Net::IsValidSessionToken(command.sessionToken) || command.membershipId == 0)
		result.result = Net::ErrorCode::InvalidSession;
	else if (m_state.state != Net::GameState::Preparing)
		result.result = Net::ErrorCode::RoomPlaying;
	else if (m_vPlayers.size() >= m_state.capacity)
		result.result = Net::ErrorCode::RoomFull;
	else
	{
		ClientPlayer player;
		player.m_PlayerData.m_sessionToken = command.sessionToken;
		m_vPlayers.push_back(player);
		targetRecipients_.push_back({command.sessionToken, command.membershipId});
		AssignPlayerAreas();
		++m_state.version.revision;
		m_state.vPlayers.push_back(m_vPlayers.back().m_PlayerData);
		result.membershipId = command.membershipId;
		result.room = m_state;
	}
	Net::SendRequest response;
	response.recipientToken = command.sessionToken;
	if (m_SendPacket && Net::PacketCodec::EncodeTcp(result, command.requestId, response.packet))
		m_SendPacket(response);
	if (result.result == Net::ErrorCode::Ok)
		SendRoomState();
	else if (m_vPlayers.empty())
	{
		PublishStateEvent(Net::RoomManagementEventType::RoomEmpty);
		RequestStop();
	}
}

void Room::PublishStateEvent(Net::RoomManagementEventType type)
{
	Net::RoomManagementEvent event;
	event.type = type;
	event.summary.roomId = m_state.version.context.roomId;
	event.summary.roomName = m_state.roomName;
	event.summary.playerCount = static_cast<std::uint8_t>(m_vPlayers.size());
	event.summary.capacity = m_state.capacity;
	event.summary.state = m_state.state;
	EnterCriticalSection(&commandCS_);
	try
	{
		m_qStateEvents.push(event);
	}
	catch (...)
	{
		LeaveCriticalSection(&commandCS_);
		throw;
	}
	LeaveCriticalSection(&commandCS_);
}

void Room::RemovePlayerFromRoom(const Net::SessionToken& token)
{
	for (auto player = m_vPlayers.begin(); player != m_vPlayers.end(); ++player)
	{
		if (player->m_PlayerData.m_sessionToken != token)
			continue;
		m_vPlayers.erase(player);
		for (auto recipient = targetRecipients_.begin(); recipient != targetRecipients_.end(); ++recipient)
		{
			if (recipient->sessionToken == token)
			{
				targetRecipients_.erase(recipient);
				break;
			}
		}
		++m_state.version.revision;
		if (m_vPlayers.empty())
		{
			m_state.vPlayers.clear();
			PublishStateEvent(Net::RoomManagementEventType::RoomEmpty);
			RequestStop();
		}
		else if (m_state.state == Net::GameState::Playing && m_vPlayers.size() == 1)
		{
			targets_->ClearTargets();
			FinishMatch(Net::MatchEndReason::TooFewPlayers, GetTickCount64());
		}
		else
		{
			if (m_state.state == Net::GameState::Results && m_vPlayers.size() == 1)
			{
				m_state.state = Net::GameState::Preparing;
				Net::PlayerData& remaining = m_vPlayers.front().m_PlayerData;
				remaining.ready = remaining.mapLoaded != 0
					? Net::ReadyState::Waiting : Net::ReadyState::Connecting;
			}
			SendRoomState();
			StartGameIfReady();
		}
		return;
	}
}

void Room::SetPlayerLoaded(const Net::SessionToken& token)
{
	if (m_state.state != Net::GameState::Preparing)
		return;

	for (ClientPlayer& player : m_vPlayers)
	{
		Net::PlayerData& data = player.m_PlayerData;
		if (data.m_sessionToken != token)
			continue;
		if (data.mapLoaded != 0)
			return;

		data.mapLoaded = 1;
		data.ready = Net::ReadyState::Waiting;
		++m_state.version.revision;
		SendRoomState();
		return;
	}
}

void Room::SetPlayerReady(const Net::RoomCommand& command, bool ready)
{
	for (ClientPlayer& player : m_vPlayers)
	{
		Net::PlayerData& data = player.m_PlayerData;
		if (data.m_sessionToken != command.sessionToken)
			continue;
		if ((m_state.state != Net::GameState::Preparing && m_state.state != Net::GameState::Results)
			|| data.mapLoaded == 0)
		{
			Net::RequestRejected rejected;
			rejected.reason = data.mapLoaded == 0
				? Net::ErrorCode::MapNotLoaded : Net::ErrorCode::RoomPlaying;
			rejected.context = m_state.version.context;
			Net::SendRequest response;
			response.recipientToken = command.sessionToken;
			if (m_SendPacket && Net::PacketCodec::EncodeTcp(rejected, command.requestId, response.packet))
				m_SendPacket(response);
			return;
		}

		if (ready && m_state.state == Net::GameState::Results && m_vPlayers.size() == 1)
		{
			m_state.state = Net::GameState::Preparing;
			data.ready = Net::ReadyState::Waiting;
			++m_state.version.revision;
			SendRoomState();
			return;
		}

		Net::ReadyState next = ready ? Net::ReadyState::Ready : Net::ReadyState::Waiting;
		if (data.ready == next)
			return;
		data.ready = next;
		++m_state.version.revision;
		SendRoomState();
		StartGameIfReady();
		return;
	}
}

bool Room::AreAllPlayersReady() const
{
	if (m_vPlayers.size() < Net::MinPlayersToStart || m_vPlayers.size() > Net::MaxPlayers)
		return false;
	for (const ClientPlayer& player : m_vPlayers)
	{
		const Net::PlayerData& data = player.m_PlayerData;
		if (data.mapLoaded == 0 || data.ready != Net::ReadyState::Ready)
			return false;
	}
	return true;
}

void Room::StartGameIfReady()
{
	if (m_state.state != Net::GameState::Preparing && m_state.state != Net::GameState::Results)
		return;
	if (!AreAllPlayersReady())
		return;

	Net::ServerTimeMs nowMs = GetTickCount64();
	stageController_.StartGame(m_state.rules, *targets_, nowMs);
	nextMatchTimeAtMs_ = nowMs + 1000;
	++m_state.version.context.matchId;
	++m_state.version.revision;
	m_state.state = Net::GameState::Playing;
	m_state.vPlayers.clear();
	for (ClientPlayer& player : m_vPlayers)
	{
		player.m_PlayerData.ready = Net::ReadyState::Playing;
		player.m_PlayerData.stats = {};
		for (const Net::AreaData& area : m_state.vAreas)
		{
			if (area.areaId == player.m_PlayerData.areaId)
			{
				player.m_PlayerData.pose = SpawnPoseForArea(area);
				break;
			}
		}
		player.m_nLastShotId = 0;
		// 클라이언트도 새 경기에서 입력 순번을 0부터 시작한다.
		player.m_nLastProcessedInput = 0;
		player.m_nLastMovementTimeMs = 0;
		player.m_bHasProcessedInput = false;
		m_state.vPlayers.push_back(player.m_PlayerData);
	}

	Net::GameStarted event;
	event.version = m_state.version;
	event.serverTimeMs = nowMs;
	event.startsAtMs = nowMs;
	event.endsAtMs = nowMs + m_state.rules.durationMs;
	event.rules = m_state.rules;
	event.players = m_state.vPlayers;
	Net::PacketData packet;
	if (m_SendPacket && Net::PacketCodec::EncodeTcp(event, 0, packet))
	{
		for (const Net::PlayerData& player : m_state.vPlayers)
			m_SendPacket(Net::SendRequest{player.m_sessionToken, packet});
	}
	PublishStateEvent(Net::RoomManagementEventType::SummaryChanged);
}

void Room::SendRoomState()
{
	// 참가자 정보는 방이 소유한 현재 상태에서 복사한다.
	m_state.vPlayers.clear();
	for (const ClientPlayer& player : m_vPlayers)
		m_state.vPlayers.push_back(player.m_PlayerData);
	PublishStateEvent(Net::RoomManagementEventType::SummaryChanged);

	if (!m_SendPacket)
		return;

	Net::RoomState state;
	state.room = m_state;
	Net::PacketData packet;
	if (!Net::PacketCodec::EncodeTcp(state, 0, packet))
		return;

	for (const ClientPlayer& player : m_vPlayers)
	{
		Net::SendRequest request;
		request.recipientToken = player.m_PlayerData.m_sessionToken;
		request.packet = packet;
		m_SendPacket(request);
	}
}

bool Room::StartRoomThread()
{
	if (roomThread_ != nullptr || stopRequested_)
		return false;

	roomThread_ = CreateThread(nullptr, 0, RoomProc, this, 0, nullptr);
	if (roomThread_ == nullptr)
	{
		stopRequested_ = true;
		return false;
	}
	return true;
}

void Room::StopRoom()
{
	RequestStop();
	if (roomThread_ != nullptr)
	{
		WaitForSingleObject(roomThread_, INFINITE);
		CloseHandle(roomThread_);
		roomThread_ = nullptr;
	}
}

bool Room::IsThreadFinished() const
{
	return roomThread_ != nullptr
		&& WaitForSingleObject(roomThread_, 0) == WAIT_OBJECT_0;
}

DWORD WINAPI Room::RoomProc(LPVOID parameter)
{
	Room* room = static_cast<Room*>(parameter);
	DWORD result = 0;
	const DWORD intervalMs = 1000 / Net::ServerTickRate;
	const DWORD remainderMs = 1000 % Net::ServerTickRate;
	DWORD accumulatedRemainder = 0;
	ULONGLONG nextTick = GetTickCount64();

	while (!room->stopRequested_)
	{
		try
		{
			room->Tick();
		}
		catch (...)
		{
			room->RequestStop();
			fputs("방 갱신 중 예외가 발생하여 방 스레드를 종료합니다.\n", stderr);
			result = 1;
			break;
		}

		// 나눗셈의 나머지를 쌓아 초당 갱신 횟수가 어긋나지 않게 한다.
		nextTick += intervalMs;
		accumulatedRemainder += remainderMs;
		if (accumulatedRemainder >= Net::ServerTickRate)
		{
			++nextTick;
			accumulatedRemainder -= Net::ServerTickRate;
		}

		ULONGLONG now = GetTickCount64();
		if (now < nextTick && !room->stopRequested_)
			Sleep(static_cast<DWORD>(nextTick - now));
		else if (now > nextTick + intervalMs)
			nextTick = now; // 늦어진 갱신을 한꺼번에 반복하지 않는다.
	}
	return result;
}

void Room::RequestStop()
{
	stopRequested_ = true;
}

bool Room::AddCommand(const Net::RoomCommand& command)
{
	EnterCriticalSection(&commandCS_);
	if (stopRequested_)
	{
		LeaveCriticalSection(&commandCS_);
		return false;
	}
	try
	{
		commandQueue_.push(command);
	}
	catch (...)
	{
		LeaveCriticalSection(&commandCS_);
		throw;
	}
	LeaveCriticalSection(&commandCS_);
	return true;
}

std::queue<Net::RoomManagementEvent> Room::TakeStateEvents()
{
	std::queue<Net::RoomManagementEvent> events;
	EnterCriticalSection(&commandCS_);
	events.swap(m_qStateEvents);
	LeaveCriticalSection(&commandCS_);
	return events;
}

void Room::ProcessCommands()
{
	// 명령만 옮긴 뒤 잠금을 풀어 서버 메인이 다음 명령을 넣을 수 있게 한다.
	std::queue<Net::RoomCommand> commands;
	EnterCriticalSection(&commandCS_);
	commands.swap(commandQueue_);
	LeaveCriticalSection(&commandCS_);

	while (!commands.empty() && !stopRequested_)
	{
		Net::RoomCommand command = commands.front();
		commands.pop();
		ProcessCommand(command);
	}
}

void Room::ProcessCommand(const Net::RoomCommand& command)
{
	const Net::MatchContext& context = m_state.version.context;
	if (command.context.roomId != context.roomId)
		return;
	const Net::RoomEnterCommand* enter = std::get_if<Net::RoomEnterCommand>(&command.body);
	if (enter)
	{
		// 대기 중 보낸 요청이라도 처리할 때 경기가 시작됐으면 입장 거절을 돌려준다.
		EnterPlayer(command, *enter);
		return;
	}

	bool member = false;
	for (const TargetRecipient& recipient : targetRecipients_)
	{
		if (recipient.sessionToken == command.sessionToken && recipient.membershipId == command.membershipId)
		{
			member = true;
			break;
		}
	}
	if (!member)
		return;

	// 종료는 경기 시작 공지가 송신되기 전의 경기 번호로도 도착할 수 있다.
	if (std::get_if<Net::ClientDisconnected>(&command.body))
	{
		RemovePlayerFromRoom(command.sessionToken);
		return;
	}
	const Net::LeaveRoomRequest* leave = std::get_if<Net::LeaveRoomRequest>(&command.body);
	if (leave)
	{
		if (leave->roomId != context.roomId)
			return;
		Net::LeaveRoomResult result;
		result.roomId = context.roomId;
		Net::SendRequest response;
		response.recipientToken = command.sessionToken;
		if (m_SendPacket && Net::PacketCodec::EncodeTcp(result, command.requestId, response.packet))
			m_SendPacket(response);
		RemovePlayerFromRoom(command.sessionToken);
		return;
	}
	if (command.context.matchId != context.matchId)
		return;
	const Net::MapLoaded* loaded = std::get_if<Net::MapLoaded>(&command.body);
	if (loaded)
	{
		if (loaded->roomId == context.roomId)
			SetPlayerLoaded(command.sessionToken);
		return;
	}
	const Net::ReadyChangeRequest* ready = std::get_if<Net::ReadyChangeRequest>(&command.body);
	if (ready)
	{
		if (ready->roomId == context.roomId)
			SetPlayerReady(command, ready->ready != 0);
		return;
	}
	const Net::FireRequest* shot = std::get_if<Net::FireRequest>(&command.body);
	if (shot)
	{
		RecvShoot(command, *shot);
		return;
	}
	const Net::PlayerTransform* input = std::get_if<Net::PlayerTransform>(&command.body);
	if (input)
		UpdatePlayerTransform(command.sessionToken, *input, command.receivedAtMs);
}

void Room::Tick()
{
	if (stopRequested_)
		return;

	// Advance server targets and finish expired matches before judging queued shots.
	Net::ServerTimeMs nowMs = GetTickCount64();
	if (m_state.state == Net::GameState::Playing)
	{
		Net::GameState state = stageController_.UpdateMatch(m_state.rules, *targets_, nowMs);
		if (state == Net::GameState::Results)
		{
			++m_state.version.revision;
			FinishMatch(Net::MatchEndReason::TimeLimit, stageController_.GetEndsAtMs());
		}
	}

	ProcessCommands();
	if (stopRequested_ || m_state.state != Net::GameState::Playing)
		return;

	// StageController owns the 0.5-second spawn cadence; do not fill targets again here.
	SendTargetPositions(GetTickCount64());
	SendTransformData();
	if (nowMs >= nextMatchTimeAtMs_)
	{
		SendMatchTime(nowMs);
		nextMatchTimeAtMs_ = nowMs + 1000;
	}
}

void Room::SendMatchTime(Net::ServerTimeMs nowMs)
{
	if (!m_SendPacket) return;

	Net::MatchTime time{m_state.version.context, nowMs, stageController_.GetEndsAtMs()};
	Net::PacketData packet;
	if (!Net::PacketCodec::EncodeTcp(time, 0, packet)) return;

	for (const Net::PlayerData& player : m_state.vPlayers)
		m_SendPacket(Net::SendRequest{player.m_sessionToken, packet});
}

void Room::FinishMatch(Net::MatchEndReason reason, Net::ServerTimeMs endedAtMs)
{
	m_state.state = Net::GameState::Results;
	for (ClientPlayer& player : m_vPlayers)
		player.m_PlayerData.ready = Net::ReadyState::Waiting;
	SendRoomState();
	SendGameResults(reason, endedAtMs);
	SendTargetPositions(endedAtMs);
}

void Room::SendGameResults(Net::MatchEndReason reason, Net::ServerTimeMs endedAtMs)
{
	if (!m_SendPacket) return;

	Net::GameResults result;
	result.room = m_state;
	result.endedAtMs = endedAtMs;
	result.reason = reason;
	result.players = stageController_.JudgeWhoWins(result.room.vPlayers);

	Net::PacketData packet;
	if (!Net::PacketCodec::EncodeTcp(result, 0, packet)) return;

	for (const Net::PlayerData& player : result.room.vPlayers)
		m_SendPacket(Net::SendRequest{player.m_sessionToken, packet});
}

void Room::RecvShoot(const Net::RoomCommand& command, const Net::FireRequest& request)
{
	auto player = std::find_if(m_vPlayers.begin(), m_vPlayers.end(), [&](const ClientPlayer& entry)
	{
		return entry.m_PlayerData.m_sessionToken == command.sessionToken;
	});
	if (player == m_vPlayers.end())
		return;

	Net::ErrorCode error = Net::ErrorCode::Ok;

	if (m_state.state != Net::GameState::Playing)
	{
		error = Net::ErrorCode::NotPlaying;
	}
	else if (request.context.roomId != m_state.version.context.roomId
		|| request.context.matchId != m_state.version.context.matchId || request.membershipId != command.membershipId)
	{
		error = Net::ErrorCode::StaleMatch;
	}
	else if (request.shotId == 0 || (player->m_nLastShotId != 0
		&& !Net::IsNewerSequence(request.shotId, player->m_nLastShotId)))
	{
		error = Net::ErrorCode::DuplicateShot;
	}

	if (error != Net::ErrorCode::Ok)
	{
		Net::RequestRejected rejected;
		rejected.reason = error;
		rejected.context = m_state.version.context;
		Net::SendRequest response;
		response.recipientToken = command.sessionToken;
		if (m_SendPacket && Net::PacketCodec::EncodeTcp(rejected, command.requestId, response.packet))
			m_SendPacket(response);
		return;
	}

	player->m_nLastShotId = request.shotId;
	Net::ShotResolved result = JudgeShoot(*player, request, GetTickCount64());
	SendShootResult(result, command.requestId);
}

Net::ShotResolved Room::JudgeShoot(ClientPlayer& player, const Net::FireRequest& request, Net::ServerTimeMs nowMs)
{
	glm::vec3 direction = glm::vec3(request.shooterTransform * glm::vec4(0, 0, -1, 0));
	Net::ShotResolved result;
	result.shooterToken = player.m_PlayerData.m_sessionToken;
	result.shotId = request.shotId;
	result.outcome = targets_->TargetHits(request.origin, direction, m_vWorldBoxes, m_state.rules, nowMs);
	++player.m_PlayerData.stats.shotsFired;

	if (result.outcome == Net::ShotOutcome::HitTarget)
		++player.m_PlayerData.stats.score;

	++m_state.version.revision;
	result.version = m_state.version;
	result.shooterStats = player.m_PlayerData.stats;

	return result;
}

void Room::SendShootResult(const Net::ShotResolved& result, std::uint32_t requestId)
{
	if (!m_SendPacket) return;

	Net::PacketData packet;

	if (!Net::PacketCodec::EncodeTcp(result, requestId, packet)) return;

	for (const TargetRecipient& recipient : targetRecipients_)
	{
		Net::SendRequest response;
		response.recipientToken = recipient.sessionToken;
		response.packet = packet;
		m_SendPacket(response);
	}
}

bool Room::UpdatePlayerTransform(const Net::SessionToken& token,
	const Net::PlayerTransform& input, Net::ServerTimeMs receivedAtMs)
{
	//방이 플레이 중인가
	if (m_state.state != Net::GameState::Playing)
		return false;

	//토큰과 일치하는 플레이어 찾기
	const auto player = std::find_if(m_vPlayers.begin(), m_vPlayers.end(), [&](const ClientPlayer& entry)
	{
		return entry.m_PlayerData.m_sessionToken == token;
	});
	if (player == m_vPlayers.end())
		return false;

	//찾은 플레이어가 배정받은 구역과 일치하는 구역 탐색(이동 구역 경계 제한을 위해)
	const auto area = std::find_if(m_state.vAreas.begin(), m_state.vAreas.end(), [&](const Net::AreaData& entry)
	{
		return entry.areaId == player->m_PlayerData.areaId;
	});

	//구역 탐색 성공한 경우 이동 계산 후 리턴
	return area != m_state.vAreas.end() && player->ApplyMovement(input, *area, m_vWorldBoxes, receivedAtMs);
}

void Room::SendTransformData()
{
	const Net::MatchContext& context = m_state.version.context;
	if (stopRequested_ || m_state.state != Net::GameState::Playing ||
		!m_SendPacket || targetRecipients_.empty() || context.roomId == 0 || context.matchId == 0 ||
		m_vPlayers.size() > Net::MaxPlayers)
		return;

	//스냅샷(순간적인 방의 상태)을 생성한 서버시각
	Net::ServerTimeMs nowMs = GetTickCount64();
	Net::UdpPacket<Net::PlayerSnapshot> snapshot;

	//data는 패킷의 실제 데이터 부분을 레퍼런스로 갖는 변수임.
	Net::PlayerSnapshot& data = snapshot.packetData;
	data.serverTimeMs = nowMs;
	//리비전 = 방 상태 갱신 순번
	//클라 입장에서 패킷 데이터를 받아 변환한 뒤, 리비전을 먼저 체크해서
	//클라가 기록한 마지막 방 상태 순번보다 이전 순번인 경우 => 이후 처리는 하지 않음
	data.requiredRevision = m_state.version.revision;
	data.playerCount = static_cast<std::uint8_t>(m_vPlayers.size());

	//서버 이동·충돌 처리가 끝난 실제 플레이어 데이터를 기록
	for (size_t index = 0; index < m_vPlayers.size(); ++index)
	{
		//토큰
		data.players[index].m_sessionToken = m_vPlayers[index].m_PlayerData.m_sessionToken;
		//현재 변환 상태
		data.players[index].pose = m_vPlayers[index].m_PlayerData.pose;
		//마지막으로 처리한 이동 요청 순번
		data.players[index].lastProcessedInput = m_vPlayers[index].m_nLastProcessedInput;
	}

	//헤더 설정
	snapshot.header.type = Net::UdpType::PlayerSnapshot;
	snapshot.header.context = context;
	snapshot.header.sequence = ++m_nSnapshotSequence;
	snapshot.header.serverTick = static_cast<std::uint32_t>(nowMs * Net::ServerTickRate / 1000);

	// 본문은 동일하고, 헤더의 수신자 토큰과 재입장 식별자만 각 접속자에 맞춘다.
	for (const TargetRecipient& recipient : targetRecipients_)
	{
		snapshot.header.m_sessionToken = recipient.sessionToken;
		snapshot.header.membershipId = recipient.membershipId;
		Net::SendRequest request{recipient.sessionToken, {}};

		//데이터 네트워크 바이트로 변환하여 저장
		if (Net::PacketCodec::EncodeUdp(snapshot, request.packet))
			//전송
			m_SendPacket(request);
	}
}

void Room::SendTargetPositions(Net::ServerTimeMs nowMs)
{
	const Net::MatchContext& context = m_state.version.context;
	if (!m_SendPacket || targetRecipients_.empty() || context.roomId == 0 || context.matchId == 0)
		return;

	std::vector<Net::TargetMotionData> activeTargets = targets_->GetActiveTargets(nowMs);
	Net::UdpPacket<Net::TargetSnapshot> snapshot;
	snapshot.packetData.targetCount = static_cast<std::uint16_t>(activeTargets.size());
	std::copy(activeTargets.begin(), activeTargets.end(), snapshot.packetData.targets.begin());

	Net::UdpHeader& header = snapshot.header;
	header.type = Net::UdpType::TargetSnapshot;
	header.context = context;
	header.sequence = ++m_nSnapshotSequence;
	header.serverTick = static_cast<std::uint32_t>(nowMs * Net::ServerTickRate / 1000);

	for (const TargetRecipient& recipient : targetRecipients_)
	{
		header.m_sessionToken = recipient.sessionToken;
		header.membershipId = recipient.membershipId;
		Net::SendRequest request{recipient.sessionToken, {}};
		if (Net::PacketCodec::EncodeUdp(snapshot, request.packet))
			m_SendPacket(request);
	}
}
