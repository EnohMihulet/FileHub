#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <ostream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>

#define PORT 8080
#define BUFFER_SIZE 4096
#define FILEHUB "./filehub"

typedef struct {
	std::string method;
	std::string path;
	std::string httpVersion;
} RequestLine;

typedef struct {
	RequestLine requestLine;
	std::unordered_map<std::string, std::string> headers;
	std::string body;
} HttpRequest;

typedef std::string HttpResponse;

typedef struct {
	std::string name;
	std::string filename;
	std::string contentType;
	std::string body;
} MultipartFile;

enum ResponseStatusCode {
	OK,
	BadRequest,
	NotFound,
	MethodNotAllowed,
	InternalServerError,
};

const std::string getResponseStatusMessage(ResponseStatusCode code) {
	switch (code) {
	case OK: return "200 OK";
	case BadRequest: return "400 Bad Request";
	case NotFound: return "404 Not Found";
	case MethodNotAllowed: return "405 Method Not Allowed";
	case InternalServerError: return "500 Internal Server Error";
	}
}


void handleClient(int);

int parseRequestBuffer(HttpRequest&, const std::string&, bool=false);
int parseMultipartFormData(const std::string&, std::vector<MultipartFile>&, const std::string&);

int getFilesInHub(std::string, std::vector<std::string>&);

int writeTextResponse(const HttpRequest&, HttpResponse&, const std::string&, const ResponseStatusCode);
int writeFileResponse(const HttpRequest&, HttpResponse&, const std::string&, const int);
int writeErrorResponse(const HttpRequest&, HttpResponse&, const ResponseStatusCode);

int writeFileDisplayHTML(std::string& body, const std::vector<std::string>&);
int writeFileUploadHTML(std::string& body);


std::mutex mtx;
std::vector<std::string> filesInFileHub;


int main() {
	if (!std::filesystem::exists(FILEHUB) || !std::filesystem::is_directory(FILEHUB)) {
		std::cerr << "fileHub does not exist" << std::endl;
		return 1;
	}

	if (getFilesInHub(FILEHUB, filesInFileHub) == -1) {
		std::cerr << "getFilesInHub() failed" << std::endl;
		return 1;
	}
		
	int serverFD = socket(AF_INET, SOCK_STREAM, 0);
	if (serverFD == -1) {
		std::cerr << "socket() Failed" << std::endl;
		return 1;
	}

	int opt = 1;
	if (setsockopt(serverFD, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) == -1) {
		std::cerr << "setsockopt() Failed" << std::endl;
		return 1;
	}

	sockaddr_in serverAdr;
	serverAdr.sin_family = AF_INET;
	serverAdr.sin_addr.s_addr = INADDR_ANY;
	serverAdr.sin_port = htons(PORT);

	if (bind(serverFD, (struct sockaddr *)&serverAdr, sizeof(serverAdr)) == -1) {
		std::cerr << "bind() Failed" << std::endl;
		close(serverFD);
		return 1;
	}

	if (listen(serverFD, 5) == -1) {
		std::cerr << "listen() Failed" << std::endl;
		close(serverFD);
		return 1;
	}

	std::cout << "Listening on port " << PORT << std::endl;

	while (true) {
		sockaddr_in clientAdr;
		socklen_t clientAdrLen = sizeof(clientAdr);\
		int clientSocket = accept(serverFD, (struct sockaddr *)&clientAdr, &clientAdrLen);
		if (clientSocket == -1) {
			std::cerr << "accept() Failed" << std::endl;
			continue;
		}
		
		std::thread(handleClient, clientSocket).detach();
	}
	close(serverFD);
	return 0;
}


void handleClient(int clientSocket) {
	std::cout << "Client " << std::this_thread::get_id() << " connected." << std::endl;

	while (true) {
		std::string requestBuffer;
		HttpRequest httpRequest;
		while (true) {
			char recvBuf[BUFFER_SIZE];
			int recvLen = recv(clientSocket, recvBuf, BUFFER_SIZE, 0);
			if (recvLen <= 0) {
				close(clientSocket);
				std::cout << "Client disconnected" << std::endl;
				return;
			}
			requestBuffer.append(recvBuf);

			int headerEnd = requestBuffer.find("\r\n\r\n");
			if (headerEnd == std::string::npos) continue;
			
			HttpRequest tempRequest;
			parseRequestBuffer(tempRequest, requestBuffer.substr(0, headerEnd));
			if (tempRequest.requestLine.method == "GET") {
				httpRequest = {std::move(tempRequest)};
				break;
			}
			int found = tempRequest.headers.count("Content-Length");
			int contentLen;
			if (found == 0) {
				std::cerr << "parseRequestBuffer() Failed: Content-Length not found" << std::endl;
				contentLen = 0;
			}
			else {
				contentLen = std::stoi(tempRequest.headers["Content-Length"]);
			}
			

			if (requestBuffer.size() >= headerEnd + 4 + contentLen) {
				parseRequestBuffer(httpRequest, requestBuffer.c_str());
				break;
			}
		}

		std::string requestMethod = httpRequest.requestLine.method;
		std::string requestPath = httpRequest.requestLine.path;
		HttpResponse httpResponse;
		std::string responseBody;
		
		if (requestMethod == "GET") {
			if (requestPath == "/") {
				responseBody = "<html><body>";
				{
					std::lock_guard<std::mutex> lock(mtx);
					writeFileDisplayHTML(responseBody, filesInFileHub);
				}
				writeFileUploadHTML(responseBody);
				responseBody += "</body></html>";
				writeTextResponse(httpRequest, httpResponse, responseBody, OK);
				send(clientSocket, httpResponse.c_str(), httpResponse.size(), 0);
				continue;
			} 
			else {
				std::lock_guard<std::mutex> lock(mtx);
				std::string filePath = "." + requestPath;
				if (std::filesystem::exists(filePath)) {
					std::ifstream file(filePath, std::ios::binary);
					if (!file) {
						writeErrorResponse(httpRequest, httpResponse, InternalServerError);
						send(clientSocket, httpResponse.c_str(), httpResponse.size(), 0);
					} 
					else {
						std::vector<char> fileBuffer((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
						writeFileResponse(httpRequest, httpResponse, requestPath, fileBuffer.size());
						send(clientSocket, httpResponse.c_str(), httpResponse.size(), 0);
						send(clientSocket, fileBuffer.data(), fileBuffer.size(), 0);
						continue;
					}
				} 
				else {
					writeErrorResponse(httpRequest, httpResponse, NotFound);
					send(clientSocket, httpResponse.c_str(), httpResponse.size(), 0);
					continue;
				}
			}
		}
		else if (requestMethod == "POST") {
			if (httpRequest.headers["Content-Type"].find("multipart/form-data") == std::string::npos || httpRequest.requestLine.path != "/") {
				writeErrorResponse(httpRequest, httpResponse, BadRequest);
				send(clientSocket, httpResponse.c_str(), httpResponse.size(), 0);
				continue;
			}
			std::string& contentType = httpRequest.headers["Content-Type"]; 
			std::string boundary{contentType.begin() + contentType.find("=") + 1, contentType.end()};
			std::vector<MultipartFile> multipartFormData;

			if (parseMultipartFormData(httpRequest.body, multipartFormData, boundary) == -1) {
				writeErrorResponse(httpRequest, httpResponse, BadRequest);
				send(clientSocket, httpResponse.c_str(), httpResponse.size(), 0);
				continue;
			}
			else {
				bool uploadFailed = false;
				for (auto& fileForm : multipartFormData) {
					std::string filename = FILEHUB + ("/" + fileForm.filename);

					std::lock_guard<std::mutex> lock(mtx);

					std::ofstream uploadedFile(filename, std::ios::binary);
					if (uploadedFile.is_open()) {
						uploadedFile << fileForm.body;
					}
					else {
						std::cout << "Failed to open file" << std::endl;
						writeErrorResponse(httpRequest, httpResponse, InternalServerError);
						send(clientSocket, httpResponse.c_str(), httpResponse.size(), 0);
						uploadFailed = true;
						break;
					}
				}
				if (uploadFailed) continue;

				{
					std::lock_guard<std::mutex> lock(mtx);
					if (getFilesInHub(FILEHUB, filesInFileHub) == -1) {
						std::cerr << "Updating files in filehub failed" << std::endl;
						break;
					}
				}
				
				responseBody = "<html><body>";
				responseBody += "Sucessfully uploaded file<br>";
				{
					std::lock_guard<std::mutex> lock(mtx);
					writeFileDisplayHTML(responseBody, filesInFileHub);
				}
				writeFileUploadHTML(responseBody);
				responseBody += "</body></html>";
				writeTextResponse(httpRequest, httpResponse, responseBody, OK);
				send(clientSocket, httpResponse.c_str(), httpResponse.size(), 0);
				continue;
			}
		}
		else {
			writeErrorResponse(httpRequest, httpResponse, MethodNotAllowed);
			send(clientSocket, httpResponse.c_str(), httpResponse.size(), 0);
			continue;
		}
	}
}

int getFilesInDirectory(std::string directory, std::vector<std::string>& filesInDirectory) {
	for (const auto &entry : std::filesystem::directory_iterator (directory)) {
		if (std::filesystem::is_directory(entry.status())) {
			std::string nextDir = directory + "/" + std::string(entry.path().filename());
			if(getFilesInDirectory(nextDir, filesInDirectory) == -1) return -1;
		}
		else if (std::filesystem::is_regular_file(entry.status())) {
			filesInDirectory.push_back(directory + "/" + std::string(entry.path().filename()));
		}
	}
	std::sort(filesInDirectory.begin(), filesInDirectory.end());
	return 0;
}

int getFilesInHub(std::string directory, std::vector<std::string>& filesInFileHub) {
	static bool needClear = true;
	if (needClear) {
		filesInFileHub.clear();
		needClear = false;
	}

	for (const auto &entry : std::filesystem::directory_iterator (directory)) {
		if (std::filesystem::is_directory(entry.status())) {
			std::string nextDir = directory + "/" + std::string(entry.path().filename());
			if(getFilesInHub(nextDir, filesInFileHub) == -1) return -1;
		}
		else if (std::filesystem::is_regular_file(entry.status())) {
			filesInFileHub.push_back(directory + "/" + std::string(entry.path().filename()));
		}
	}
	std::sort(filesInFileHub.begin(), filesInFileHub.end());
	return 0;
}


int parseRequestBuffer(HttpRequest &httpRequest, const std::string& requestBuffer, bool headersOnly) {
	httpRequest.requestLine = {"", "", ""};
	httpRequest.headers.clear();
	httpRequest.body = "";

	enum requestComponent { ReqLine, Headers, Body };
	requestComponent currentComponent = ReqLine;

	std::string token, key;
	for (int i = 0; i < requestBuffer.size(); ++i) {
		char c = requestBuffer[i];
		if (currentComponent == ReqLine) {
			if (c == ' ') {
				if (httpRequest.requestLine.method == "") httpRequest.requestLine.method = token;
				else httpRequest.requestLine.path = token;
				token.clear();
				continue;
			}
			else if (c == '\r') {
				httpRequest.requestLine.httpVersion = token;
				token.clear();
				i++;
				currentComponent = Headers;
				continue;
			}
		} 
		else if (currentComponent == Headers) {
			if (c == ':' && requestBuffer[i + 1] == ' ') {
				key = token;
				token.clear();
				i++;
				continue;
			}
			else if (c == '\r') {
				if (!key.empty()) httpRequest.headers[key] = token;
				key.clear();
				token.clear();
				if (i + 3 < requestBuffer.size() && requestBuffer[i + 2] == '\r') {
					i += 3;
					currentComponent = Body;
					continue;
				}
				i += 1;
				continue;
			}
		} 
		else if (currentComponent == Body && !headersOnly) {
			httpRequest.body += c;
			continue;
		}
		else {
			return 0;
		}
		token += c;
	}
	return 0;
}

int parseMultipartFormData(const std::string& body, std::vector<MultipartFile>& multipartFormData, const std::string& boundary) {
	int lenOfBoundary = boundary.size();
	enum { ContentDisp, Name, Filename, ContentType, Body };

	int boundaryStartIndex = body.find(boundary);
	if (boundaryStartIndex == std::string::npos) {
		std::cerr << "multipartFormData(): no boundary found." << std::endl;
		return -1;
	}

	while (boundaryStartIndex != std::string::npos) {
		int boundaryEndIndex = body.find(boundary, boundaryStartIndex + lenOfBoundary);
		std::string part{body.begin() + boundaryStartIndex + lenOfBoundary, body.begin() + boundaryEndIndex - 2};
		MultipartFile multipartFile;
		int start = 0; 

		std::string key = "name=\"";
		start = part.find(key) + key.size();
		char c = part[start];
		while (c != '\"') {
			multipartFile.name += c;
			c = part[++start];
		}
		key = "filename=\"";
		start = part.find(key) + key.size();
		c = part[start];
		while (c != '\"') {
			multipartFile.filename += c;
			c = part[++start];
		}
		key = "Content-Type: ";
		start = part.find(key) + key.size();
		c = part[start];
		while (c != '\r') {
			multipartFile.contentType += c;
			c = part[++start];
		}
		multipartFile.body = {part.begin() + start + 4, part.end() - 2};
		multipartFormData.push_back(multipartFile);
		
		boundaryStartIndex = body.find(boundary, boundaryEndIndex + lenOfBoundary);
	}
	return 0;
}

int writeFileResponse(const HttpRequest& httpRequest, HttpResponse& httpResponse, const std::string& filePath, const int bodySize) {
	httpResponse = httpRequest.requestLine.httpVersion + " 200 OK\r\n";
	httpResponse += "Content-Type: application/octet-stream\r\n";
	httpResponse += "Content-Length: " + std::to_string(bodySize) + "\r\n";
	httpResponse += "Content-Disposition: attatchment; filename=\"" + std::string{filePath.begin() + 1, filePath.end()} + "\"\r\n\r\n";
	return 0;
}


int writeTextResponse(const HttpRequest& httpRequest, HttpResponse& httpResponse, const std::string& body, const ResponseStatusCode code) {
	httpResponse = httpRequest.requestLine.httpVersion + getResponseStatusMessage(code) + "\r\n";
	httpResponse += "Content-Type: text/html\r\n";
	httpResponse += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
	httpResponse += body;
	return 0;
}

int writeErrorResponse(const HttpRequest& httpRequest, HttpResponse& httpResponse, const ResponseStatusCode code) {
	std::string body = "<html><body>" + getResponseStatusMessage(code) + "</body></html>";
	httpResponse = httpRequest.requestLine.httpVersion + getResponseStatusMessage(code) + "\r\n";
	httpResponse += "Content-Type: text/html\r\n";
	httpResponse += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
	httpResponse += body;
	return 0;
}

int writeFileDisplayHTML(std::string& body, const std::vector<std::string>& filesInFileHub) {
	std::string fileOrDirectoryName = "";
	int indentSize = 0;
	for (const auto& filename : filesInFileHub) {
		for (int i = 0; i < filename.size(); i++) {
			if (i <= 9) continue;
				char c = filename[i];
			if (c == '/') {
				body += "<img style=\"padding-left:" + std::to_string(20*indentSize) + "px;\" src=./folder-icon.png height=24 width=24>";
				body += "<span>" + fileOrDirectoryName + "</span><br>";
				fileOrDirectoryName = "";
				indentSize += 1;
				continue;
			}
			fileOrDirectoryName += c;
		}
		body += "<a style=\"padding-left:" + std::to_string(20*indentSize) + "px;\" href=" + filename + ">" + fileOrDirectoryName + "</a><br>";
		fileOrDirectoryName = "";
		indentSize = 0;
	}
	return 0;
}

int writeFileUploadHTML(std::string& body) {
	body += "<form actions=\"/upload\" method=\"POST\" enctype=\"multipart/form-data\"><br>";
	body += "<input type=\"file\" name=\"file\"><br>";
	body += "<input type=\"submit\">";
	body += "</form>";
	return 0;
}
