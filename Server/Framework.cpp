#include "pch.h"
#include "Framework.h"
#include "NetworkServer.h"
#include "RoomManager.h"

Framework::Framework() = default;

Framework::~Framework()
{
    StopServer();
}

bool Framework::StartServer(std::uint16_t tcpPort, std::uint16_t udpPort)
{
    if (network_ != nullptr)
        return false;
    network_ = std::make_unique<NetworkServer>();
    roomManager_ = std::make_unique<RoomManager>([this](const Net::SendRequest& request)
    {
        return network_->SendPacket(request);
    });
    network_->SetRoomManager(roomManager_.get());
    if (!network_->SetCommandSink([this](const Net::RoomCommand& command)
        {
            return roomManager_->AddCommand(command);
        }) || !network_->StartNetwork(tcpPort, udpPort))
    {
        network_.reset();
        roomManager_.reset();
        return false;
    }
    return true;
}

void Framework::RunServer(const std::function<bool()>& shouldStop)
{
    if (network_ == nullptr || runInProgress_ || stopInProgress_)
        return;

    runInProgress_ = true;
    struct RunGuard
    {
        bool& running;
        ~RunGuard() { running = false; }
    } guard{runInProgress_};
    network_->NetworkLoop(shouldStop);
}

void Framework::StopServer()
{
    if (network_ == nullptr || stopInProgress_)
        return;

    if (runInProgress_)
    {
        network_->StopNetwork();
        return;
    }

    stopInProgress_ = true;
    // 방 스레드를 먼저 합류시켜 송신 큐를 더 이상 사용하지 않도록 한다.
    if (roomManager_ != nullptr)
        roomManager_->StopRooms();

    network_->StopNetwork();
    network_.reset();
    roomManager_.reset();
    stopInProgress_ = false;
}


namespace
{
    bool StopFromInput()
    {
        const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode = 0;
        if (GetConsoleMode(input, &mode))
        {
            DWORD pending = 0;
            if (!GetNumberOfConsoleInputEvents(input, &pending))
                return true;

            while (pending-- > 0)
            {
                INPUT_RECORD event{};
                DWORD read = 0;
                if (!ReadConsoleInputW(input, &event, 1, &read))
                    return true;
                if (read != 0 && event.EventType == KEY_EVENT && event.Event.KeyEvent.bKeyDown &&
                    event.Event.KeyEvent.wVirtualKeyCode == VK_RETURN)
                    return true;
            }
            return false;
        }

        char buffer[256];
        DWORD available = sizeof(buffer);
        if (GetFileType(input) == FILE_TYPE_PIPE)
        {
            if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr))
                return true;
            if (available == 0)
                return false;
        }
        DWORD read = 0;
        const DWORD length = (available < sizeof(buffer)) ? available : sizeof(buffer);
        return !ReadFile(input, buffer, length, &read, nullptr) || read == 0 ||
            memchr(buffer, '\n', read) != nullptr || memchr(buffer, '\r', read) != nullptr;
    }

    void PrintServerAddresses()
    {
        char host[256]{};
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* addresses = nullptr;
        if (gethostname(host, sizeof(host)) != 0 || getaddrinfo(host, nullptr, &hints, &addresses) != 0)
        {
            printf("Could not determine server IPv4 address.\n");
            return;
        }
        for (addrinfo* entry = addresses; entry; entry = entry->ai_next)
        {
            auto* address = reinterpret_cast<sockaddr_in*>(entry->ai_addr);
            char ip[INET_ADDRSTRLEN]{};
            if (InetNtopA(AF_INET, &address->sin_addr, ip, sizeof(ip)))
                printf("Server IPv4: %s\n", ip);
        }
        freeaddrinfo(addresses);
    }
}

int main()
{
    Framework framework;
    if (!framework.StartServer(Net::TcpPort, Net::UdpPort))
    {
        printf("Server start failed.\n");
        return 1;
    }
    PrintServerAddresses();
    printf("Server started: TCP %u / UDP %u. Press Enter to stop.\n", Net::TcpPort, Net::UdpPort);
    framework.RunServer(StopFromInput);
    framework.StopServer();
    return 0;
}
