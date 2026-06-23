<?php
/**
 * Live-style mysqli API for smart_prawn_parameters.php
 *
 * POST contract:
 * - Body includes "new_reading": true (pond monitor firmware) → always INSERT new row (new id).
 * - Body includes numeric "id" → UPDATE that row only (e.g. ammonia ESP on specific row).
 * - Else (no id, no new_reading) → UPDATE latest row for pond, or INSERT if table empty (legacy).
 */
header("Content-Type: application/json");
include "config.php";

ini_set('display_errors', '1');
error_reporting(E_ALL);

function sendResponse($success, $data = [], $message = "") {
    echo json_encode([
        "success" => $success,
        "data" => $data,
        "message" => $message
    ], JSON_PRETTY_PRINT);
    exit;
}

if (!isset($conn) || $conn->connect_error) {
    sendResponse(false, [], "Database connection failed");
}

if ($_SERVER['REQUEST_METHOD'] === 'POST') {
    $raw = file_get_contents("php://input");
    $json = json_decode($raw, true) ?? [];
    $body = array_merge($_POST, $json);

    $pond_name_string = trim((string)($body['pond_name'] ?? ''));
    $record_id        = isset($body['id']) && is_numeric($body['id']) ? (int)$body['id'] : null;

    if ($pond_name_string === '') {
        sendResponse(false, [], "pond_name is required");
    }

    $temperature = isset($body['temperature']) && is_numeric($body['temperature']) ? (float)$body['temperature'] : null;
    $pH          = isset($body['pH']) || isset($body['ph'])
                   ? (is_numeric($body['pH'] ?? $body['ph']) ? (float)($body['pH'] ?? $body['ph']) : null)
                   : null;
    $salinity    = isset($body['salinity']) && is_numeric($body['salinity']) ? (float)$body['salinity'] : null;
    $ammonia     = isset($body['ammonia']) && is_numeric($body['ammonia']) ? (float)$body['ammonia'] : null;
    $water_level = isset($body['water_level']) && is_numeric($body['water_level']) ? (float)$body['water_level'] : null;

    $stmt = $conn->prepare("SELECT id FROM ponds WHERE pond_name = ?");
    $stmt->bind_param("s", $pond_name_string);
    $stmt->execute();
    $pond = $stmt->get_result()->fetch_assoc();
    $stmt->close();

    if (!$pond) {
        sendResponse(false, [], "Invalid pond_name");
    }
    $pond_id = (int)$pond['id'];

    // ===== UPDATE SPECIFIC RECORD (e.g. ammonia ESP sends id + ammonia) =====
    if ($record_id !== null) {
        $sql = "UPDATE water_quality_parameters SET updated_at = CURRENT_TIMESTAMP";
        $types = "";
        $values = [];

        if ($temperature !== null) { $sql .= ", temperature = ?"; $types .= "d"; $values[] = $temperature; }
        if ($pH !== null)         { $sql .= ", pH = ?";         $types .= "d"; $values[] = $pH; }
        if ($salinity !== null)   { $sql .= ", salinity = ?";   $types .= "d"; $values[] = $salinity; }
        if ($ammonia !== null)    { $sql .= ", ammonia = ?";    $types .= "d"; $values[] = $ammonia; }
        if ($water_level !== null){ $sql .= ", water_level = ?"; $types .= "d"; $values[] = $water_level; }

        $sql .= " WHERE id = ? AND pond_id = ?";
        $types .= "ii";
        $values[] = $record_id;
        $values[] = $pond_id;

        $stmt = $conn->prepare($sql);
        $stmt->bind_param($types, ...$values);

        if ($stmt->execute()) {
            if ($stmt->affected_rows > 0) {
                sendResponse(true, [], "Record updated successfully");
            } else {
                sendResponse(false, [], "Record not found or no changes made");
            }
        } else {
            sendResponse(false, [], "Update failed: " . $stmt->error);
        }
        $stmt->close();
        $conn->close();
        exit;
    }

    // ===== NEW BATCH: pond monitor sends new_reading=true — always INSERT (new id) =====
    if (!empty($body['new_reading'])) {
        $sql = "INSERT INTO water_quality_parameters 
                (pond_id, temperature, pH, salinity, ammonia, water_level, updated_at)
                VALUES (?, ?, ?, ?, ?, ?, CURRENT_TIMESTAMP)";

        $stmt = $conn->prepare($sql);
        $stmt->bind_param("iddddd",
            $pond_id,
            $temperature,
            $pH,
            $salinity,
            $ammonia,
            $water_level
        );

        if ($stmt->execute()) {
            sendResponse(true, ["id" => $stmt->insert_id], "New water quality record added");
        } else {
            sendResponse(false, [], "Insert failed: " . $stmt->error);
        }
        $stmt->close();
        $conn->close();
        exit;
    }

    // ===== LEGACY: UPDATE latest for pond, or INSERT if no rows =====
    $stmt = $conn->prepare("
        SELECT id FROM water_quality_parameters 
        WHERE pond_id = ? 
        ORDER BY updated_at DESC LIMIT 1
    ");
    $stmt->bind_param("i", $pond_id);
    $stmt->execute();
    $latest = $stmt->get_result()->fetch_assoc();
    $stmt->close();

    if ($latest) {
        $sql = "UPDATE water_quality_parameters SET updated_at = CURRENT_TIMESTAMP";
        $types = "";
        $values = [];

        if ($temperature !== null) { $sql .= ", temperature = ?"; $types .= "d"; $values[] = $temperature; }
        if ($pH !== null)         { $sql .= ", pH = ?";         $types .= "d"; $values[] = $pH; }
        if ($salinity !== null)   { $sql .= ", salinity = ?";   $types .= "d"; $values[] = $salinity; }
        if ($ammonia !== null)    { $sql .= ", ammonia = ?";    $types .= "d"; $values[] = $ammonia; }
        if ($water_level !== null){ $sql .= ", water_level = ?"; $types .= "d"; $values[] = $water_level; }

        $sql .= " WHERE id = ?";
        $types .= "i";
        $values[] = $latest['id'];

        $stmt = $conn->prepare($sql);
        $stmt->bind_param($types, ...$values);

        if ($stmt->execute()) {
            sendResponse(true, [], "Water quality updated successfully (latest record)");
        } else {
            sendResponse(false, [], "Update failed: " . $stmt->error);
        }
    } else {
        $sql = "INSERT INTO water_quality_parameters 
                (pond_id, temperature, pH, salinity, ammonia, water_level, updated_at)
                VALUES (?, ?, ?, ?, ?, ?, CURRENT_TIMESTAMP)";

        $stmt = $conn->prepare($sql);
        $stmt->bind_param("iddddd",
            $pond_id,
            $temperature,
            $pH,
            $salinity,
            $ammonia,
            $water_level
        );

        if ($stmt->execute()) {
            sendResponse(true, ["id" => $stmt->insert_id], "New water quality record added");
        } else {
            sendResponse(false, [], "Insert failed: " . $stmt->error);
        }
    }

    if (isset($stmt)) {
        $stmt->close();
    }
}

elseif ($_SERVER['REQUEST_METHOD'] === 'GET') {
    $pond_name_string = $_GET['pond_name'] ?? '';
    $record_id        = isset($_GET['id']) && is_numeric($_GET['id']) ? (int)$_GET['id'] : null;

    if ($record_id !== null) {
        $stmt = $conn->prepare("
            SELECT wqp.*, p.pond_name AS pond_code
            FROM water_quality_parameters wqp
            JOIN ponds p ON wqp.pond_id = p.id
            WHERE wqp.id = ?
        ");
        $stmt->bind_param("i", $record_id);
    }
    elseif ($pond_name_string) {
        $stmt = $conn->prepare("
            SELECT wqp.*, p.pond_name AS pond_code
            FROM water_quality_parameters wqp
            JOIN ponds p ON wqp.pond_id = p.id
            WHERE p.pond_name = ?
            ORDER BY wqp.updated_at DESC
        ");
        $stmt->bind_param("s", $pond_name_string);
    } else {
        $stmt = $conn->prepare("
            SELECT wqp.*, p.pond_name AS pond_code
            FROM water_quality_parameters wqp
            JOIN ponds p ON wqp.pond_id = p.id
            ORDER BY wqp.updated_at DESC
        ");
    }

    $stmt->execute();
    $result = $stmt->get_result();

    if ($record_id !== null) {
        $data = $result->fetch_assoc();
    } else {
        $data = $result->fetch_all(MYSQLI_ASSOC);
    }

    $stmt->close();
    sendResponse(true, $data ?? [], "Data retrieved successfully");
}
else {
    sendResponse(false, [], "Invalid request method");
}

$conn->close();
