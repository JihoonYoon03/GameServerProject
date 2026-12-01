#pragma once
#include "../Shared/NetworkMessages.h"
#include "Client.h"
#include "RoomManager.h"

struct sockaddr_in;

class RoomManager;

class NetworkServer
{
public:
	NetworkServer();
	~NetworkServer();
	NetworkServer(const NetworkServer&) = delete;
	NetworkServer& operator=(const NetworkServer&) = delete;
	void SetRoomManager(RoomManager* manager) { m_pRoomManager = manager; }
	void FlushSendQueue();
	bool SendTcpPending(Client& client);
	// 생성한 제어 스레드에서 시작과 정리, 소멸을 수행한다.
	bool StartNetwork(std::uint16_t tcpPort, std::uint16_t udpPort);
	void NetworkLoop(const std::function<bool()>& shouldStop = {});
	// 제어 스레드에서 시작 전에 지정한다. 종료가 끝날 때까지 콜백이 참조하는 객체를 유지한다.
	// 콜백은 같은 제어 스레드에서 호출되고, 명령을 큐에 수락하면 true를 반환한다. 참조는 호출 중에만 유효하다.
	bool SetCommandSink(const std::function<bool(const Net::RoomCommand&)>& sink);
	void AcceptPlayer();

	//Player의 UDP 접속 요청 처리 함수
	void RegisterPlayerUDP(const Net::UdpHeader& header, const sockaddr_in& sourceAddress);

	//소켓을 통해 세션 토큰 찾는 함수
    bool ValidateSender(SOCKET tcpSocket, Net::SessionToken& verifiedSender) const;
	//UDP용 ValidateSender
    bool ValidateSender(const Net::UdpHeader& header, const sockaddr_in& sourceAddress,
        Net::SessionToken& verifiedSender);

	void OnClientDisconnected(const Net::SessionToken& m_sessionToken);
	// 확인된 발신자와 패킷을 방 명령 큐로 전달하며 게임 상태는 직접 바꾸지 않는다.
	void DispatchPacket(const Net::SessionToken& verifiedSender,
		const Net::PacketData& packet);
	// 방 스레드의 송신 요청을 큐에 넣고 실제 소켓 송신은 통신 스레드가 담당한다.
	bool SendPacket(const Net::SendRequest& request);

	// 다른 스레드와 명령 콜백은 종료를 요청하고, 소유자가 루프 종료 후 정리한다.
	void StopNetwork();

private:
	bool ApplyRoomResponse(Client& client, const Net::PacketData& packet);
	void RequestRoomEntry(Client& client, const Net::TcpHeader& header, Net::RoomId roomId, const std::string& roomName = {});
	void RejectRoomEntry(Client& client, std::uint32_t requestId, Net::ErrorCode reason);
	bool ReceiveTcp(Client& client);
	void ReceiveUdp();
	bool NotifyCommand(const Net::RoomCommand& command);
	std::function<bool(const Net::RoomCommand&)> m_commandSink;
	const DWORD m_ControlThreadId;
	bool m_bLoopRunning = false;
	bool m_bInvokingCommandSink = false;
	bool m_bCleanupInProgress = false;
	bool m_bWinsockStarted = false;
	std::uint16_t m_UDPPort = 0;
	SOCKET							m_SockListen = INVALID_SOCKET;
	SOCKET							m_SockUDP = INVALID_SOCKET;

	//클라이언트 목록
	std::vector<Client>				m_vClients;

	//클라에 보낼 UDP 패킷 저장하는 큐. 방이 넣고 통신 쓰레드가 꺼내 씀
	std::queue<Net::SendRequest>	m_qSendQueue;
	//큐를 여러 쓰레드에서 사용하므로 보호 필요
	CRITICAL_SECTION				m_CSSendQueue;

	RoomManager*					m_pRoomManager = nullptr;
	
	//통신 쓰레드 종료 요청 여부. StopNetwork에서 호출, 원자적으로 값 변경됨
	std::atomic<bool>				m_bStopRequested{true};
};