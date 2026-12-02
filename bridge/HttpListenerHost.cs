using System;
using System.Collections.Generic;
using System.Globalization;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;

namespace UnityTools
{
    internal sealed class HttpListenerHost
    {
        private readonly Func<string, string, string, IDictionary<string, string>, string> handler;
        private readonly int requestedPort;
        private TcpListener listener;
        private volatile bool running;
        public int Port { get; private set; }

        public HttpListenerHost(Func<string, string, string, IDictionary<string, string>, string> handler, int requestedPort)
        {
            this.handler = handler;
            this.requestedPort = requestedPort;
        }

        public void Start()
        {
            listener = new TcpListener(IPAddress.Loopback, requestedPort);
            listener.Start();
            Port = ((IPEndPoint)listener.LocalEndpoint).Port;
            running = true;
            new Thread(Loop) { IsBackground = true }.Start();
        }

        public void Stop()
        {
            running = false;
            try { listener?.Stop(); } catch { }
        }

        private void Loop()
        {
            while (running)
            {
                TcpClient client;
                try { client = listener.AcceptTcpClient(); }
                catch { if (!running) break; continue; }
                ThreadPool.QueueUserWorkItem(_ => Handle(client));
            }
        }

        private void Handle(TcpClient client)
        {
            try
            {
                using (client)
                using (var stream = client.GetStream())
                {
                    stream.ReadTimeout = 15000;
                    stream.WriteTimeout = 15000;
                    var first = ReadLine(stream);
                    if (first == null) return;
                    var parts = first.Split(' ');
                    if (parts.Length != 3) return;
                    var headers = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                    int headerSize = first.Length;
                    while (true)
                    {
                        var line = ReadLine(stream);
                        if (line == null) return;
                        if (line.Length == 0) break;
                        headerSize += line.Length;
                        if (headerSize > 65536) return;
                        var colon = line.IndexOf(':');
                        if (colon <= 0) return;
                        headers[line.Substring(0, colon).Trim()] = line.Substring(colon + 1).Trim();
                    }
                    string length;
                    long contentLength = 0;
                    const int maxBodyBytes = 1024 * 1024;
                    if (headers.TryGetValue("Content-Length", out length))
                    {
                        if (!Int64.TryParse(length, NumberStyles.Integer, CultureInfo.InvariantCulture, out contentLength) || contentLength < 0)
                        {
                            WriteErrorResponse(stream, 400, "Bad Request", "{\"ok\":false,\"state\":\"not-executed\",\"error\":\"invalid-content-length\"}");
                            return;
                        }
                        if (contentLength > maxBodyBytes)
                        {
                            WriteErrorResponse(stream, 413, "Payload Too Large", "{\"ok\":false,\"state\":\"not-executed\",\"error\":\"payload-too-large\"}");
                            return;
                        }
                    }
                    var body = new byte[(int)contentLength];
                    var received = 0;
                    while (received < (int)contentLength)
                    {
                        var count = stream.Read(body, received, (int)contentLength - received);
                        if (count <= 0) return;
                        received += count;
                    }
                    var responseBody = handler(parts[0], parts[1].Split('?')[0], Encoding.UTF8.GetString(body), headers);
                    var bytes = Encoding.UTF8.GetBytes(responseBody);
                    var responseHeader = Encoding.ASCII.GetBytes("HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\nContent-Length: "
                        + bytes.Length + "\r\nConnection: close\r\n\r\n");
                    stream.Write(responseHeader, 0, responseHeader.Length);
                    stream.Write(bytes, 0, bytes.Length);
                }
            }
            catch { }
        }

        private static void WriteErrorResponse(NetworkStream stream, int statusCode, string reasonPhrase, string jsonBody)
        {
            var bytes = Encoding.UTF8.GetBytes(jsonBody);
            var responseHeader = Encoding.ASCII.GetBytes(
                "HTTP/1.1 " + statusCode + " " + reasonPhrase + "\r\n"
                + "Content-Type: application/json; charset=utf-8\r\n"
                + "Content-Length: " + bytes.Length + "\r\n"
                + "Connection: close\r\n\r\n");
            stream.Write(responseHeader, 0, responseHeader.Length);
            stream.Write(bytes, 0, bytes.Length);
        }

        private static string ReadLine(NetworkStream stream)
        {
            var result = new StringBuilder();
            while (true)
            {
                var value = stream.ReadByte();
                if (value < 0) return null;
                if (value == '\n') return result.ToString().TrimEnd('\r');
                result.Append((char)value);
                if (result.Length > 65536) return null;
            }
        }
    }
}
