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
        private const int MaxConcurrentRequests = 16;
        private const int MaxHeaderBytes = 65536;
        private const int MaxBodyBytes = 1024 * 1024;
        private const int SlotWaitTimeoutMs = 15000;
        private const int StopJoinTimeoutMs = 2000;
        private const int StopDrainTimeoutMs = 5000;

        private readonly Func<string, string, string, IDictionary<string, string>, string> _handler;
        private readonly int _requestedPort;
        private readonly SemaphoreSlim _concurrencyGate = new SemaphoreSlim(MaxConcurrentRequests, MaxConcurrentRequests);
        private readonly object _flightLock = new object();
        private readonly ManualResetEvent _idleEvent = new ManualResetEvent(true);
        private TcpListener _listener;
        private Thread _acceptThread;
        private volatile bool _running;
        private int _inFlight;
        public int Port { get; private set; }

        public HttpListenerHost(Func<string, string, string, IDictionary<string, string>, string> handler, int requestedPort)
        {
            _handler = handler;
            _requestedPort = requestedPort;
        }

        public void Start()
        {
            _listener = new TcpListener(IPAddress.Loopback, _requestedPort);
            _listener.Start();
            Port = ((IPEndPoint)_listener.LocalEndpoint).Port;
            _running = true;
            _acceptThread = new Thread(Loop) { IsBackground = true };
            _acceptThread.Start();
        }

        public void Stop()
        {
            _running = false;
            try { _listener?.Stop(); } catch { }
            var thread = _acceptThread;
            _acceptThread = null;
            if (thread != null && thread.IsAlive && thread != Thread.CurrentThread)
            {
                try { thread.Join(StopJoinTimeoutMs); } catch { }
            }
            try { _idleEvent.WaitOne(StopDrainTimeoutMs); } catch { }
        }

        private void Loop()
        {
            while (_running)
            {
                TcpClient client;
                try { client = _listener.AcceptTcpClient(); }
                catch { if (!_running) break; continue; }

                if (!_running)
                {
                    CloseQuietly(client);
                    break;
                }

                if (!AcquireSlot())
                {
                    if (_running)
                    {
                        try
                        {
                            using (client)
                            using (var s = client.GetStream())
                            {
                                s.WriteTimeout = 2000;
                                WriteErrorResponse(client, s, 429, "Too Many Requests",
                                    "{\"ok\":false,\"state\":\"not-executed\",\"error\":\"too-many-requests\"}");
                            }
                        }
                        catch { }
                    }
                    else
                    {
                        CloseQuietly(client);
                    }
                    continue;
                }

                lock (_flightLock)
                {
                    if (!_running)
                    {
                        _concurrencyGate.Release();
                        CloseQuietly(client);
                        break;
                    }
                    ++_inFlight;
                    _idleEvent.Reset();
                }

                try
                {
                    if (!ThreadPool.QueueUserWorkItem(_ => HandleTracked(client)))
                    {
                        DecrementInFlight();
                        _concurrencyGate.Release();
                        CloseQuietly(client);
                    }
                }
                catch
                {
                    DecrementInFlight();
                    _concurrencyGate.Release();
                    CloseQuietly(client);
                }
            }
        }

        private bool AcquireSlot()
        {
            int waited = 0;
            while (_running && waited < SlotWaitTimeoutMs)
            {
                int step = Math.Min(250, SlotWaitTimeoutMs - waited);
                if (_concurrencyGate.Wait(step)) return true;
                waited += step;
            }
            return false;
        }

        private void DecrementInFlight()
        {
            lock (_flightLock)
            {
                if (_inFlight > 0) --_inFlight;
                if (_inFlight == 0) _idleEvent.Set();
            }
        }

        private void HandleTracked(TcpClient client)
        {
            try
            {
                Handle(client);
            }
            finally
            {
                DecrementInFlight();
                _concurrencyGate.Release();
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
                        if (headerSize > MaxHeaderBytes) return;
                        var colon = line.IndexOf(':');
                        if (colon <= 0) return;
                        var key = line.Substring(0, colon).Trim();
                        var val = line.Substring(colon + 1).Trim();
                        string prev;
                        if (headers.TryGetValue(key, out prev)
                            && (String.Equals(key, "Host", StringComparison.OrdinalIgnoreCase)
                                || String.Equals(key, "Sec-Fetch-Site", StringComparison.OrdinalIgnoreCase)))
                        {
                            headers[key] = prev + "," + val;
                        }
                        else
                        {
                            headers[key] = val;
                        }
                    }

                    if (headers.ContainsKey("Origin"))
                    {
                        WriteErrorResponse(client, stream, 403, "Forbidden",
                            "{\"ok\":false,\"state\":\"not-executed\",\"error\":\"cross-origin-forbidden\"}");
                        return;
                    }
                    string fetchSite;
                    if (headers.TryGetValue("Sec-Fetch-Site", out fetchSite)
                        && !String.Equals(fetchSite.Trim(), "none", StringComparison.OrdinalIgnoreCase))
                    {
                        WriteErrorResponse(client, stream, 403, "Forbidden",
                            "{\"ok\":false,\"state\":\"not-executed\",\"error\":\"cross-origin-forbidden\"}");
                        return;
                    }
                    string hostHeader;
                    if (headers.TryGetValue("Host", out hostHeader) && !IsValidLoopbackHost(hostHeader))
                    {
                        WriteErrorResponse(client, stream, 403, "Forbidden",
                            "{\"ok\":false,\"state\":\"not-executed\",\"error\":\"invalid-host\"}");
                        return;
                    }

                    string length;
                    long contentLength = 0;
                    if (headers.TryGetValue("Content-Length", out length))
                    {
                        if (!Int64.TryParse(length, NumberStyles.Integer, CultureInfo.InvariantCulture, out contentLength) || contentLength < 0)
                        {
                            WriteErrorResponse(client, stream, 400, "Bad Request",
                                "{\"ok\":false,\"state\":\"not-executed\",\"error\":\"invalid-content-length\"}");
                            return;
                        }
                        if (contentLength > MaxBodyBytes)
                        {
                            WriteErrorResponse(client, stream, 413, "Payload Too Large",
                                "{\"ok\":false,\"state\":\"not-executed\",\"error\":\"payload-too-large\"}");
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

                    var responseBody = _handler(parts[0], parts[1].Split('?')[0], Encoding.UTF8.GetString(body), headers);
                    var bytes = Encoding.UTF8.GetBytes(responseBody);
                    var responseHeader = Encoding.ASCII.GetBytes(
                        "HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\nContent-Length: "
                        + bytes.Length + "\r\nConnection: close\r\n\r\n");
                    stream.Write(responseHeader, 0, responseHeader.Length);
                    stream.Write(bytes, 0, bytes.Length);
                    stream.Flush();
                }
            }
            catch { }
        }

        private static bool IsValidLoopbackHost(string hostHeader)
        {
            if (String.IsNullOrEmpty(hostHeader)) return false;
            var h = hostHeader.Trim();
            if (h.Length == 0) return false;
            for (int i = 0; i < h.Length; ++i)
            {
                char c = h[i];
                if (c <= 0x20 || c >= 0x7F || c == ',') return false;
            }
            if (h[0] == '[')
            {
                int close = h.IndexOf(']');
                if (close <= 1) return false;
                var addr = h.Substring(1, close - 1);
                if (!String.Equals(addr, "::1", StringComparison.Ordinal)) return false;
                if (close == h.Length - 1) return true;
                if (h[close + 1] != ':') return false;
                return IsValidPort(h.Substring(close + 2));
            }
            int colon = h.IndexOf(':');
            string hostPart = colon >= 0 ? h.Substring(0, colon) : h;
            if (!String.Equals(hostPart, "127.0.0.1", StringComparison.Ordinal)
                && !String.Equals(hostPart, "localhost", StringComparison.OrdinalIgnoreCase))
            {
                return false;
            }
            if (colon < 0) return true;
            return IsValidPort(h.Substring(colon + 1));
        }

        private static bool IsValidPort(string portPart)
        {
            if (String.IsNullOrEmpty(portPart) || portPart.Length > 5) return false;
            for (int i = 0; i < portPart.Length; ++i)
            {
                if (portPart[i] < '0' || portPart[i] > '9') return false;
            }
            int port;
            return Int32.TryParse(portPart, NumberStyles.None, CultureInfo.InvariantCulture, out port)
                && port >= 1 && port <= 65535;
        }

        private static void WriteErrorResponse(TcpClient client, NetworkStream stream, int statusCode, string reasonPhrase, string jsonBody)
        {
            var bytes = Encoding.UTF8.GetBytes(jsonBody);
            var responseHeader = Encoding.ASCII.GetBytes(
                "HTTP/1.1 " + statusCode + " " + reasonPhrase + "\r\n"
                + "Content-Type: application/json; charset=utf-8\r\n"
                + "Content-Length: " + bytes.Length + "\r\n"
                + "Connection: close\r\n\r\n");
            stream.Write(responseHeader, 0, responseHeader.Length);
            stream.Write(bytes, 0, bytes.Length);
            stream.Flush();
            try { client.Client.Shutdown(SocketShutdown.Send); } catch { }
            try
            {
                var discard = new byte[1024];
                int drained = 0;
                while (stream.DataAvailable && drained < 65536)
                {
                    int n = stream.Read(discard, 0, discard.Length);
                    if (n <= 0) break;
                    drained += n;
                }
            }
            catch { }
        }

        private static void CloseQuietly(TcpClient client)
        {
            if (client == null) return;
            try { client.Close(); } catch { }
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
                if (result.Length > MaxHeaderBytes) return null;
            }
        }
    }
}
