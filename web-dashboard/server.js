const express = require('express');
const http = require('http');
const WebSocket = require('ws');

const app = express();
const server = http.createServer(app);
const wss = new WebSocket.Server({ server });

app.use(express.json({ limit: '50mb' })); // ← ADDED: Better JSON handling
app.use(express.static('.'));

let connectedClients = [];

wss.on('connection', (ws) => {
    console.log('✅ New WebSocket client connected');
    connectedClients.push(ws);
    
    ws.on('close', () => {
        console.log('❌ Client disconnected');
        connectedClients = connectedClients.filter(client => client !== ws);
    });
});

// ======================== FIXED: Better validation ========================
app.post('/api/report-accident', (req, res) => {
    console.log('\n📨 POST request received');
    console.log('Received data:', JSON.stringify(req.body, null, 2));
    
    const gpsData = req.body;
    
    // Accept numbers OR strings that can be converted
    let latitude = gpsData.latitude;
    let longitude = gpsData.longitude;
    
    // Convert to numbers if they're strings
    if (typeof latitude === 'string') latitude = parseFloat(latitude);
    if (typeof longitude === 'string') longitude = parseFloat(longitude);
    
    // Validate
    if (isNaN(latitude) || isNaN(longitude)) {
        console.error('❌ Validation failed!');
        return res.status(400).json({ 
            error: 'Invalid coordinates - must be numbers',
            received: req.body,
            latitude_type: typeof gpsData.latitude,
            longitude_type: typeof gpsData.longitude
        });
    }
    
    console.log('✅ Valid GPS data received:', { latitude, longitude });
    
    // Broadcast to WebSocket clients
    const broadcastData = {
        latitude: latitude,
        longitude: longitude,
        severity: gpsData.severity || 'Low',
        speed: gpsData.speed || 0,
        timestamp: gpsData.timestamp || Date.now()
    };
    
    connectedClients.forEach(client => {
        if (client.readyState === WebSocket.OPEN) {
            client.send(JSON.stringify(broadcastData));
        }
    });
    
    console.log(`📤 Broadcasted to ${connectedClients.length} clients`);
    
    res.status(200).json({ 
        success: true, 
        message: 'GPS data received',
        clientsNotified: connectedClients.length
    });
});
// ============================================================================

// Test endpoint
app.get('/api/status', (req, res) => {
    res.json({
        status: 'OK',
        connectedClients: connectedClients.length,
        port: 3000
    });
});

server.listen(3000, () => {
    console.log('🚀 Server running on http://localhost:3000');
    console.log('📍 POST to: http://localhost:3000/api/report-accident');
});
