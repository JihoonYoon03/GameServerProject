#pragma once
#include "pch.h"
#include "Scene.h"
#include "Player.h"
#include "Gun.h"
#include "Target.h"
#include "StageController.h"
#include "Shared/NetworkPackets.h"

class NetworkClient;

class ShootingScene : public Scene
{
public:
	void Initialize() override;
	void Update(float deltaTime, const Input& input) override;
	Hud GetHud() const override;
	void ApplyPlayerCommand(const PlayerCommand& command, float deltaTime);

	// 세션 제어를 연결하고, 이동·표적·화면 함수는 각 담당 일정에서 구현한다.
	bool SetNetworkSession(NetworkClient& network, const Net::RoomEnterResult& result);
	void SendMapLoaded();
	bool IsPreparing() const;
	bool IsPlaying() const { return network_ && roomState_.state == Net::GameState::Playing; }
	PlayerCommand ReadPlayerInput(const Input& input) const;
	void UpdatePlayer(const PlayerCommand& command, float deltaTime);
	void UpdateCamera();
	void SendPlayerTransform();
	void RecvTransformData(const Net::PlayerSnapshot& snapshot);
	void SendShoot();
	void RecvShootResult(const Net::ShotResolved& result);
	void OnRoomStateChanged(const Net::RoomStateData& state);
	void OnReadyRejected(std::uint32_t requestId);
	void OnGameStarted(const Net::GameStarted& event);
	void DrawHUD();
	void ApplyTargetPositions(const Net::UdpHeader& header,
	    const Net::TargetSnapshot& snapshot);
	void UpdateMatchTime(const Net::MatchTime& time);
	void RecvGameResults(const Net::GameResults& result);

private:
	// 통신 참조와 세션 상태는 장면이 살아 있는 동안 메인 스레드에서만 사용한다.
	NetworkClient* network_ = nullptr;
	Net::SessionToken sessionToken_{};
	Net::MembershipId membershipId_ = 0;
	Net::RoomStateData roomState_{};
	struct ReadyChange
	{
		std::uint32_t requestId;
		bool ready;
	};
	// 입력은 바로 보내고, 아직 서버가 확인하지 않은 요청을 TCP 전송 순서대로 보관한다.
	std::queue<ReadyChange> pendingReadyChanges_;
	bool readyChangeRejected_ = false;
	const Net::PlayerData* FindLocalRoomPlayer() const;
	void UpdateReadyInput(const Input& input);
	void ConfirmReadyChange();
	Hud ShowReadyUI() const;
	bool mapLoadedSent_ = false;
	Net::MatchId startedMatchId_ = 0;
	Net::ServerTimeMs serverTimeMs_ = 0;
	Net::ServerTimeMs startsAtMs_ = 0;
	Net::ServerTimeMs endsAtMs_ = 0;
	Net::ServerTimeMs matchTimeReceivedAtMs_ = 0;
	std::vector<Net::PlayerResult> finalResults_;
	Net::MatchEndReason matchEndReason_ = Net::MatchEndReason::TimeLimit;

	struct RemoteTarget
	{
		Object* object;
		Net::TargetMotionData motion;
	};
	std::vector<RemoteTarget> remoteTargets_;
	void ApplyTargetSnapshot(const Net::TargetSnapshot& snapshot);
	void AdvanceRemoteTargets(float deltaSeconds);
	struct PlayerModel
	{
		Player* body;
		Object* head;
		Gun* gun;
	};
	std::vector<PlayerModel> remotePlayers_;
	std::shared_ptr<Material> remotePlayerMaterial_;
	std::shared_ptr<Material> gunMaterial_;
	PlayerModel AddPlayer(const Net::SessionToken& token, const std::shared_ptr<Material>& bodyMaterial, bool local);
	void RemovePlayerModel(const PlayerModel& model);
	void RemoveDepartedRemotePlayers();
	void CorrectLocalPlayerPosition(const Net::PlayerTransformEntry& entry);

	//입력을 다시 실행하는 용도가 아니라, 서버 응답과 전송 당시 위치의 차이를 구하기 위한 기록.
	struct SentPosition
	{
		Net::Sequence sequence = 0;
		glm::vec3 position{0.0f};
		bool valid = false;
	};
	//응답 처리가 끝난 기록은 비우고, 늦은 응답과 배열을 재사용한 새 요청은 sequence로 구분.
	std::array<SentPosition, 64> sentPositions_{};
	glm::vec3 ClampToPlayerArea(glm::vec3 position) const;
	Net::Sequence inputSequence_ = 0;
	Net::Sequence lastAppliedInput_ = 0;
	bool hasAppliedInput_ = false;
	float movementSendElapsed_ = 0.0f;
	Net::ShotId nextShotId_ = 1;
	Net::ShotId lastResolvedShotId_ = 0;
	Net::PlayerStats networkStats_{};
	Net::ServerTimeMs hitIndicatorUntilMs_ = 0;
	glm::mat4 shotTransform_{1.0f};

	Object* AddProp(const std::string& name, const std::shared_ptr<Mesh>& mesh, const std::shared_ptr<Material>& material, const glm::vec3& position, const glm::vec3& scale, bool solid = false);
	void SpawnTargets();
	void RemoveDestroyedTargets();
	void ClearTargets();
	void Shoot();

	// 소유권은 Scene의 objects_에 있습니다. 아래 포인터는 현재 장면에서만 사용합니다.
	Player*				 player_ = nullptr;
	Gun*				 gun_ = nullptr;
	std::vector<Target*> targets_;
	std::shared_ptr<Mesh> targetMesh_;
	std::array<std::shared_ptr<Material>, 3> targetMaterials_;
	float targetSpawnTime_ = 0.0f;
	StageController		 stages_;
	Ray					 shot_;
	bool				 hasShot_ = false;
	std::mt19937		 random_{std::random_device{}()};
};
