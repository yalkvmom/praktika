#define _CRT_SECURE_NO_WARNINGS
#include <iostream>
#include <fstream>
#include <ctime>
#include <cstring>
#include <thread>
#include <chrono>
#include <vector>
#include <sstream>
#include <iomanip>
#include <string>
#include <mutex>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#endif

#ifdef _WIN32
#define CLOSE_SOCKET closesocket
typedef int socklen_t;
#else
#define CLOSE_SOCKET close
#endif

std::mutex log_mutex;

// ====================== 1. CRC-16/MODBUS ======================
unsigned short crc16_modbus(const unsigned char* data, size_t len) {
    unsigned short crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int j = 0; j < 8; j++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0xA001;
            }
            else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

// ====================== 2. Функция времени ======================
void get_current_time(unsigned char& hour, unsigned char& minute, unsigned char& second) {
    time_t now = time(nullptr);
    struct tm* t = localtime(&now);
    hour = t->tm_hour;
    minute = t->tm_min;
    second = t->tm_sec;
}

// ====================== Логирование ======================
std::ofstream log_file;
std::string log_filename = "log.txt";
int saved_log_counter = 0;

void init_log(const char* program_name) {
    log_mutex.lock();
    log_file.open(log_filename, std::ios::app);
    if (!log_file) {
        std::cerr << "Cannot open log file" << std::endl;
        log_mutex.unlock();
        return;
    }
    time_t now = time(nullptr);
    struct tm* t = localtime(&now);
    log_file << "[" << std::put_time(t, "%Y-%m-%d %H:%M:%S") << "] "
        << "Program: " << program_name << ", started" << std::endl;
    log_file.flush();
    log_mutex.unlock();
}

void log_message(const std::string& direction, const std::string& msg_hex, int port) {
    log_mutex.lock();
    time_t now = time(nullptr);
    struct tm* t = localtime(&now);
    log_file << "[" << std::put_time(t, "%Y-%m-%d %H:%M:%S") << "] "
        << direction << " port " << port << ": " << msg_hex << std::endl;
    log_file.flush();
    log_mutex.unlock();
}

void save_protocol() {
    log_mutex.lock();
    log_file.close();
    std::string new_name = "new_log_" + std::to_string(++saved_log_counter) + ".txt";
    if (rename(log_filename.c_str(), new_name.c_str()) != 0) {
        std::cerr << "Failed to rename log file" << std::endl;
    }
    log_file.open(log_filename, std::ios::app);
    time_t now = time(nullptr);
    struct tm* t = localtime(&now);
    log_file << "[" << std::put_time(t, "%Y-%m-%d %H:%M:%S") << "] "
        << "New log created after save" << std::endl;
    log_file.flush();
    log_mutex.unlock();
}

// ====================== Сокеты ======================
#ifdef _WIN32
void init_winsock() {
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        std::cerr << "WSAStartup failed" << std::endl;
        exit(1);
    }
}
#endif

// ====================== Глобальные переменные сервера ======================
bool send_time_active = false;
std::thread timer_thread;
int server_sock1 = -1;
int server_sock2 = -1;

// ====================== Функции сервера ======================
void send_periodic_time() {
    while (send_time_active) {
        std::this_thread::sleep_for(std::chrono::seconds(30));
        if (!send_time_active) break;

        unsigned char hour, minute, second;
        get_current_time(hour, minute, second);

        // Сообщение: кол-во байт (6), час, минуты, секунды, CRC
        unsigned char msg[6];
        msg[0] = 6;  // количество байт
        msg[1] = hour;
        msg[2] = minute;
        msg[3] = second;

        unsigned short crc = crc16_modbus(msg, 4);
        msg[4] = (crc >> 8) & 0xFF;  // старший байт CRC
        msg[5] = crc & 0xFF;         // младший байт CRC

        // Отправляем на порт 2
        sockaddr_in client_addr;
        client_addr.sin_family = AF_INET;
        client_addr.sin_port = htons(9002);
        inet_pton(AF_INET, "127.0.0.1", &client_addr.sin_addr);

        sendto(server_sock2, (const char*)msg, 6, 0, (sockaddr*)&client_addr, sizeof(client_addr));

        std::stringstream ss;
        ss << std::hex << std::uppercase;
        for (int i = 0; i < 6; i++) {
            ss << std::setw(2) << std::setfill('0') << (int)msg[i] << " ";
        }
        log_message("SEND (periodic time)", ss.str(), 9002);
        std::cout << "Server sent time: " << ss.str() << std::endl;
    }
}

void server_function() {
    // Создаем сокеты
    server_sock1 = socket(AF_INET, SOCK_DGRAM, 0);
    server_sock2 = socket(AF_INET, SOCK_DGRAM, 0);

    if (server_sock1 < 0 || server_sock2 < 0) {
        std::cerr << "Failed to create sockets" << std::endl;
        return;
    }

    // Настраиваем адрес для порта 1
    sockaddr_in server_addr1;
    memset(&server_addr1, 0, sizeof(server_addr1));
    server_addr1.sin_family = AF_INET;
    server_addr1.sin_port = htons(9001);
    server_addr1.sin_addr.s_addr = INADDR_ANY;

    // Настраиваем адрес для порта 2
    sockaddr_in server_addr2;
    memset(&server_addr2, 0, sizeof(server_addr2));
    server_addr2.sin_family = AF_INET;
    server_addr2.sin_port = htons(9002);
    server_addr2.sin_addr.s_addr = INADDR_ANY;

    // Привязываем сокеты
    if (bind(server_sock1, (sockaddr*)&server_addr1, sizeof(server_addr1)) < 0) {
        std::cerr << "Failed to bind port 9001" << std::endl;
        return;
    }

    if (bind(server_sock2, (sockaddr*)&server_addr2, sizeof(server_addr2)) < 0) {
        std::cerr << "Failed to bind port 9002" << std::endl;
        return;
    }

    std::cout << "Server started on ports 9001 and 9002" << std::endl;

    // Буфер для приема сообщений
    unsigned char buffer[1024];
    sockaddr_in client_addr;
    socklen_t addr_len = sizeof(client_addr);

    while (true) {
        // Принимаем сообщение на порту 1
        int n = recvfrom(server_sock1, (char*)buffer, sizeof(buffer), 0, (sockaddr*)&client_addr, &addr_len);

        if (n > 0) {
            // Логируем полученное сообщение
            std::stringstream ss;
            ss << std::hex << std::uppercase << std::setw(2) << std::setfill('0');
            for (int i = 0; i < n; i++) {
                ss << (int)buffer[i] << " ";
            }
            log_message("RECV", ss.str(), 9001);
            std::cout << "Server received: " << ss.str() << std::endl;

            // Проверяем CRC
            if (n >= 3) {
                unsigned short crc_calc = crc16_modbus(buffer, n - 2);
                unsigned short crc_recv = (buffer[n - 2] << 8) | buffer[n - 1];
                if (crc_calc != crc_recv) {
                    std::cerr << "CRC error! Calculated: " << crc_calc << ", Received: " << crc_recv << std::endl;
                    continue;
                }
            }

            // Обрабатываем команду "Время" (байт сообщения = 0x01)
            if (n >= 2 && buffer[1] == 0x01) {
                std::cout << "Time command received" << std::endl;

                // Формируем ответ: 05 01 00 CRC_H CRC_L
                unsigned char response[5];
                response[0] = 5;      // количество байт
                response[1] = 0x01;   // байт сообщения
                response[2] = 0x00;   // код завершения

                unsigned short crc = crc16_modbus(response, 3);
                response[3] = (crc >> 8) & 0xFF;
                response[4] = crc & 0xFF;

                // Отправляем ответ
                sendto(server_sock1, (const char*)response, 5, 0, (sockaddr*)&client_addr, addr_len);

                // Логируем отправку
                std::stringstream ss_resp;
                for (int i = 0; i < 5; i++) {
                    ss_resp << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << (int)response[i] << " ";
                }
                log_message("SEND", ss_resp.str(), 9001);
                std::cout << "Server sent response: " << ss_resp.str() << std::endl;

                // Запускаем периодическую отправку времени, если еще не запущена
                if (!send_time_active) {
                    send_time_active = true;
                    if (timer_thread.joinable()) {
                        timer_thread.join();
                    }
                    timer_thread = std::thread(send_periodic_time);
                }
            }
            // Обрабатываем команду "Сохранить протокол" (байт сообщения = 0x0A)
            else if (n >= 2 && buffer[1] == 0x0A) {
                std::cout << "Save protocol command received" << std::endl;

                // Формируем ответ: 05 0A 00 CRC_H CRC_L
                unsigned char response[5];
                response[0] = 5;      // количество байт
                response[1] = 0x0A;   // байт сообщения
                response[2] = 0x00;   // код завершения

                unsigned short crc = crc16_modbus(response, 3);
                response[3] = (crc >> 8) & 0xFF;
                response[4] = crc & 0xFF;

                // Отправляем ответ
                sendto(server_sock1, (const char*)response, 5, 0, (sockaddr*)&client_addr, addr_len);

                // Логируем отправку
                std::stringstream ss_resp;
                for (int i = 0; i < 5; i++) {
                    ss_resp << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << (int)response[i] << " ";
                }
                log_message("SEND", ss_resp.str(), 9001);
                std::cout << "Server sent response: " << ss_resp.str() << std::endl;

                // Сохраняем протокол
                save_protocol();
                std::cout << "Protocol saved" << std::endl;
            }
        }
    }
}

// ====================== Клиент ======================
void client_function() {
    int client_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (client_sock < 0) {
        std::cerr << "Failed to create client socket" << std::endl;
        return;
    }

    sockaddr_in server_addr;
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(9001);
    inet_pton(AF_INET, "127.0.0.1", &server_addr.sin_addr);

    std::string command;
    while (true) {
        std::cout << "\nEnter command (time / save / exit): ";
        std::cin >> command;

        if (command == "time") {
            // Формируем сообщение: 04 01 CRC_H CRC_L
            unsigned char msg[4];
            msg[0] = 4;      // количество байт
            msg[1] = 0x01;   // байт сообщения

            unsigned short crc = crc16_modbus(msg, 2);
            msg[2] = (crc >> 8) & 0xFF;  // старший байт CRC
            msg[3] = crc & 0xFF;         // младший байт CRC

            // Отправляем сообщение
            sendto(client_sock, (const char*)msg, 4, 0, (sockaddr*)&server_addr, sizeof(server_addr));

            // Логируем отправку
            std::stringstream ss;
            ss << std::hex << std::uppercase;
            for (int i = 0; i < 4; i++) {
                ss << std::setw(2) << std::setfill('0') << (int)msg[i] << " ";
            }
            log_message("SEND", ss.str(), 9001);
            std::cout << "Client sent time command: " << ss.str() << std::endl;

            // Принимаем ответ от сервера
            unsigned char response[1024];
            sockaddr_in from_addr;
            socklen_t from_len = sizeof(from_addr);
            int n = recvfrom(client_sock, (char*)response, sizeof(response), 0, (sockaddr*)&from_addr, &from_len);

            if (n > 0) {
                std::stringstream ss_resp;
                for (int i = 0; i < n; i++) {
                    ss_resp << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << (int)response[i] << " ";
                }
                log_message("RECV", ss_resp.str(), 9001);
                std::cout << "Client received response: " << ss_resp.str() << std::endl;
            }
        }
        else if (command == "save") {
            // Формируем сообщение: 04 0A CRC_H CRC_L
            unsigned char msg[4];
            msg[0] = 4;      // количество байт
            msg[1] = 0x0A;   // байт сообщения

            unsigned short crc = crc16_modbus(msg, 2);
            msg[2] = (crc >> 8) & 0xFF;
            msg[3] = crc & 0xFF;

            // Отправляем сообщение
            sendto(client_sock, (const char*)msg, 4, 0, (sockaddr*)&server_addr, sizeof(server_addr));

            // Логируем отправку
            std::stringstream ss;
            for (int i = 0; i < 4; i++) {
                ss << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << (int)msg[i] << " ";
            }
            log_message("SEND", ss.str(), 9001);
            std::cout << "Client sent save command: " << ss.str() << std::endl;

            // Принимаем ответ от сервера
            unsigned char response[1024];
            sockaddr_in from_addr;
            socklen_t from_len = sizeof(from_addr);
            int n = recvfrom(client_sock, (char*)response, sizeof(response), 0, (sockaddr*)&from_addr, &from_len);

            if (n > 0) {
                std::stringstream ss_resp;
                for (int i = 0; i < n; i++) {
                    ss_resp << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << (int)response[i] << " ";
                }
                log_message("RECV", ss_resp.str(), 9001);
                std::cout << "Client received response: " << ss_resp.str() << std::endl;
            }
        }
        else if (command == "exit") {
            break;
        }
        else {
            std::cout << "Unknown command. Use: time, save, exit" << std::endl;
        }
    }

    CLOSE_SOCKET(client_sock);
}

// ====================== Main ======================
int main() {
#ifdef _WIN32
    init_winsock();
#endif

    // Инициализация логирования
    init_log("ClientServerApp");

    std::cout << "Starting application..." << std::endl;

    // Запускаем сервер в отдельном потоке
    std::thread server_thread(server_function);

    // Даем серверу время на запуск
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));

    // Запускаем клиента в главном потоке
    client_function();

    // Очистка ресурсов
    send_time_active = false;
    if (timer_thread.joinable()) {
        timer_thread.join();
    }

    CLOSE_SOCKET(server_sock1);
    CLOSE_SOCKET(server_sock2);

    return 0;
}