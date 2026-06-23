<?php
/**
 * Example aligned with your server script: pond_name → pond_id, INSERT when no id,
 * UPDATE when id present. ADDED: body flag update_latest (from ESP32 quality retry)
 * resolves the latest row for this pond so the retry updates instead of inserting.
 *
 * Replace smart_prawn_parameters.php (or merge the marked block) on the server.
 */
header("Content-Type: application/json");

include "config.php";

error_reporting(0);
ini_set('display_errors', 0);
ob_clean();

function sendResponse($success, $data = [], $message = "") {
    echo json_encode([
        "success" => $success,
        "data"    => $data,
        "message" => $message,
    ], JSON_PRETTY_PRINT);
    exit;
}

if (!isset($conn) || $conn->connect_error) {
    sendResponse(false, [], "Database connection failed");
}

if ($_SERVER['REQUEST_METHOD'] === 'POST') {

    $raw  = file_get_contents("php://input");
    $json = json_decode($raw, true) ?? [];
    $body = array_merge($_POST, $json);

    $id         = $body['id'] ?? null;
    $pond_name  = trim($body['pond_name'] ?? '');

    if ($pond_name === '') {
        sendResponse(false, [], "pond_name is required");
    }

    $stmt = $conn->prepare("SELECT id FROM ponds WHERE pond_name = ?");
    $stmt->bind_param("s", $pond_name);
    $stmt->execute();
    $pond = $stmt->get_result()->fetch_assoc();
    $stmt->close();

    if (!$pond) {
        sendResponse(false, [], "Invalid pond_name");
    }

    $pond_id = (int)$pond['id'];

    // ========== ADDED: ESP32 sends update_latest on post-retry sampling ==========
    $updateLatest = !empty($body['update_latest']);
    if ($updateLatest && ($id === null || $id === '' || $id === '0')) {
        $stmt = $conn->prepare(
            "SELECT id FROM water_quality_parameters WHERE pond_id = ? ORDER BY updated_at DESC, id DESC LIMIT 1"
        );
        $stmt->bind_param("i", $pond_id);
        $stmt->execute();
        $latest = $stmt->get_result()->fetch_assoc();
        $stmt->close();
        if ($latest && isset($latest['id'])) {
            $id            = (int)$latest['id'];
            $body['id']    = $id;
        }
        // If no row yet for this pond, leave $id empty → INSERT below (first reading).
    }
    // ========== end ADDED ==========

    if (empty($id)) {

        $temperature = isset($body['temperature']) ? (float)$body['temperature'] : 0.0;
        $pH          = isset($body['pH']) ? (float)$body['pH'] : 0.0;
        $salinity    = isset($body['salinity']) ? (float)$body['salinity'] : 0.0;
        $ammonia     = isset($body['ammonia']) ? (float)$body['ammonia'] : 0.0;
        $water_level = isset($body['water_level']) ? (float)$body['water_level'] : 0.0;

        $sql = "INSERT INTO water_quality_parameters 
                (pond_id, temperature, pH, salinity, ammonia, water_level)
                VALUES (?, ?, ?, ?, ?, ?)";

        $stmt = $conn->prepare($sql);
        $stmt->bind_param("iddddd", $pond_id, $temperature, $pH, $salinity, $ammonia, $water_level);

        if ($stmt->execute()) {
            $newId = (int)$conn->insert_id;
            sendResponse(true, ["id" => $newId], "Inserted successfully");
        } else {
            sendResponse(false, [], "Insert failed: " . $stmt->error);
        }

        $stmt->close();

    } else {

        if (!is_numeric($id)) {
            sendResponse(false, [], "Invalid id");
        }

        $fields = [];
        $types  = "";
        $values = [];

        if (isset($body['temperature'])) {
            $fields[] = "temperature = ?";
            $types   .= "d";
            $values[] = (float)$body['temperature'];
        }
        if (isset($body['pH'])) {
            $fields[] = "pH = ?";
            $types   .= "d";
            $values[] = (float)$body['pH'];
        }
        if (isset($body['salinity'])) {
            $fields[] = "salinity = ?";
            $types   .= "d";
            $values[] = (float)$body['salinity'];
        }
        if (isset($body['ammonia'])) {
            $fields[] = "ammonia = ?";
            $types   .= "d";
            $values[] = (float)$body['ammonia'];
        }
        if (isset($body['water_level'])) {
            $fields[] = "water_level = ?";
            $types   .= "d";
            $values[] = (float)$body['water_level'];
        }

        if (count($fields) === 0) {
            sendResponse(false, [], "No fields to update");
        }

        $sql = "UPDATE water_quality_parameters SET "
            . implode(", ", $fields)
            . ", updated_at = CURRENT_TIMESTAMP WHERE id = ?";

        $types   .= "i";
        $values[] = (int)$id;

        $stmt = $conn->prepare($sql);
        $stmt->bind_param($types, ...$values);

        if ($stmt->execute()) {
            sendResponse(true, ["id" => (int)$id], "Updated successfully");
        } else {
            sendResponse(false, [], "Update failed: " . $stmt->error);
        }

        $stmt->close();
    }
}

elseif ($_SERVER['REQUEST_METHOD'] === 'GET') {

    $pond_name = $_GET['pond_name'] ?? '';

    if ($pond_name) {
        $stmt = $conn->prepare("
            SELECT wqp.*, p.pond_name
            FROM water_quality_parameters wqp
            JOIN ponds p ON wqp.pond_id = p.id
            WHERE p.pond_name = ?
            ORDER BY wqp.updated_at DESC
        ");
        $stmt->bind_param("s", $pond_name);
    } else {
        $stmt = $conn->prepare("
            SELECT wqp.*, p.pond_name
            FROM water_quality_parameters wqp
            JOIN ponds p ON wqp.pond_id = p.id
            ORDER BY wqp.updated_at DESC
        ");
    }

    $stmt->execute();
    $data = $stmt->get_result()->fetch_all(MYSQLI_ASSOC);
    $stmt->close();

    sendResponse(true, $data, "Data retrieved successfully");
}

else {
    sendResponse(false, [], "Invalid request method");
}

$conn->close();
